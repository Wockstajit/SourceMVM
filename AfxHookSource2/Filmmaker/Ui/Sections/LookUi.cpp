// Config › Look: the Environment plumbing every card shares (LookUi.h). Ported from
// Panorama/ConfigHudEnvironmentNavJs.h: the climate table (CLD), the renderer's derived master switch
// (envEnsureEnabled / envReleaseIfIdle), the value and switch rows (cs, cw, lw), the per-card pass
// switches (envPassPill) and the card-scoped resets (envResetCmds, envAfterReset), plus the Weather
// switch and the footer's RESET LOOK from ConfigHudEnvironmentTabJs.h and ConfigHudEnvironmentStateJs.h.

#include "LookUi.h"

#include <cstdarg>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {
namespace Look {

using K = LookModel::Key;

// ---------------------------------------------------------------------------------------------- numbers

const char* NumQ(float v, int decimals) {
	char buf[48];
	snprintf(buf, sizeof(buf), "%.*f", std::max(0, decimals), (double)v);
	if (strchr(buf, '.')) {
		size_t n = strlen(buf);
		while (n > 0 && buf[n - 1] == '0') buf[--n] = 0;
		if (n > 0 && buf[n - 1] == '.') buf[--n] = 0;
	}
	if (strcmp(buf, "-0") == 0) strcpy(buf, "0");
	return Fmt("%s", buf);
}

const char* NumG(float v) {
	if (std::fabs(v) < 1e-9f) return "0";
	return Fmt("%g", (double)v);
}

// ---------------------------------------------------------------------------------------------- the climate table

namespace {

// [label, min, max, decimals, unit, offAtZero, tip(, format)], key for key as Panorama's CLD.
const Def kDefs[] = {
	{ K::StormInterval, TX("Strike interval"), 2, 60, 1, "s", false, TX("Average time between strikes. Each strike flickers a few times.") },
	{ K::StormStrength, TX("Lightning intensity"), 0, 8, 2, "", false, TX("Brightness of the bolts, the cloud glow and the light they cast.") },
	{ K::StormRadius, TX("Strike radius"), 100, 8000, 0, "u", false, TX("How far from the storm center strikes land.") },
	{ K::Coverage, TX("Cloud coverage"), 0, 1, 2, "", false, TX("How much of the sky the clouds fill.") },
	{ K::Density, TX("Cloud density"), 0, 2, 2, "", false, TX("How thick the clouds are, which sets how much sun they block.") },
	{ K::CloudBase, TX("Base height"), -2000, 32000, 0, "u", false, TX("How high the clouds start.") },
	{ K::WindSpeed, TX("Cloud speed"), -600, 600, 0, "u/s", false, TX("How fast the cloud layer drifts. The rain and snow have their own Wind speed on the Weather card.") },
	{ K::Haze, TX("Horizon haze"), 0, 2, 2, "", false, TX("Atmospheric thickening toward the horizon.") },
	{ K::Stars, TX("Stars at night"), 0, 1, 2, "", false, TX("Star brightness once the sun is below the horizon.") },
	{ K::Moon, TX("Moon brightness"), 0, 4, 2, "", true, TX("Brightness of the moon in the sky and of its light. Once the sun sets, the moon lights and shadows the map. 0 hides it.") },
	{ K::MoonPhase, TX("Phase"), 0, 1, 2, "", false, TX("The moon\xE2\x80\x99s shape: 0 is a new moon, 0.25 the first quarter, 0.5 full and 0.75 the last quarter. A fuller moon gives more light.") },
	{ K::MoonSize, TX("Moon size"), 0.1f, 12, 2, "\xC2\xB0", false, TX("Apparent size of the moon in degrees. 0.52\xC2\xB0 is the real moon; raise it for a big cinematic moon.") },
	{ K::CloudRain, TX("Rain darkening"), 0, 1, 2, "", false, TX("How dark and heavy rain and storms make the cloud layer. 0 leaves the clouds as they are.") },
	{ K::TimeOfDay, TX("Time of day"), 0, 24, 2, "", false, TX("Moves the sun and the moon. The sun rises at 6:00, is highest at noon and sets at 18:00; at night the moon lights the map."), Format::Clock },
	{ K::SunPath, TX("Sun direction"), 0, 360, 0, "\xC2\xB0", false, TX("Turns the sun\xE2\x80\x99s path: where it rises, stands at noon and sets. The moon follows it.") },
	{ K::SunHeight, TX("Sun height"), 5, 90, 0, "\xC2\xB0", false, TX("How high the sun climbs at noon. Low gives long shadows all day, like winter; 90 passes straight overhead.") },
	{ K::SunPower, TX("Sun brightness"), 0, 8, 2, "", false, TX("Brightness of the sun on surfaces and in the sky.") },
	{ K::Ambient, TX("Ambient light"), 0, 2, 2, "", false, TX("Light arriving from the sky. Map lamps have their own brightness.") },
	{ K::MapLightPower, TX("Map light power"), 0, 8, 2, "", false, TX("Brightness of the map\xE2\x80\x99s own lamps, including interior lights.") },
	{ K::PlayerFill, TX("Player fill"), 1, 4, 2, "", false, TX("Lifts players who stand in shade so they do not go black next to the walls. 1 leaves them as lit.") },
	{ K::ExposureBias, TX("Exposure bias"), -3, 3, 1, " st", false, TX("Brightens (+) or darkens (-) what Auto exposure settles on, in stops. 0 is the metered exposure.") },
	{ K::LampAngle, TX("Light source angle"), 0, 5, 2, "\xC2\xB0", false, TX("Softens map light shadows. 0 gives sharp edges. Brightness does not change.") },
	{ K::ShadowSoftness, TX("Shadow softness"), 0, 4, 2, "\xC3\x97", false, TX("Scales sun and map light shadow softness together. 1 uses the source sizes above; 0 makes both sharp.") },
	{ K::SunAngle, TX("Sun size"), 0, 5, 2, "\xC2\xB0", false, TX("0.53\xC2\xB0 is the real sun; raise it for softer shadows. Shadows stay sharp where an object touches the ground.") },
	{ K::Bounce, TX("Bounce intensity"), 0, 4, 2, "", false, TX("Light bounced off surfaces from the sun, sky and map lights. 0 turns it off; 1 is the default.") },
	{ K::BounceSteps, TX("Bounce steps/frame"), 1, 3, 0, "", false, TX("How fast bounce light settles after the lighting changes. Higher costs frame rate; 1 is the default.") },
	{ K::FogStart, TX("Start distance"), 0, 12000, 0, "u", false, TX("Clear space between the camera and the fog.") },
	{ K::FogDensity, TX("Density"), 0, 6, 2, "", false, TX("How thick the fog is.") },
	{ K::FogHeight, TX("Height"), 20, 3000, 0, "u", false, TX("How quickly the fog thins with height.") },
	{ K::FogNoise, TX("Variation"), 0, 1, 2, "", false, TX("Breaks the fog up so it is not a flat sheet.") },
	{ K::FogRange, TX("Fog distance"), 128, 12000, 0, "u", false, TX("How far from the camera the fog is lit and light shafts show.") },
	{ K::FogLightIntensity, TX("Light intensity"), 0, 4, 2, "", false, TX("How brightly the sun, added lights and map lamps light up the fog.") },
	{ K::Scatter, TX("Light scattering"), 0, 0.85f, 2, "", false, TX("How strongly light scatters forward toward the camera through the fog.") },
	{ K::GroundFog, TX("Density"), 0, 4, 2, "", true, TX("A low layer lying on the floor. Players moving through it push it aside and leave trails that drift and fill back in. Around 1 it hides the floor; 0.2 is a thin veil.") },
	{ K::GroundFogCoverage, TX("Coverage"), 0.05f, 1, 2, "", false, TX("How much of the floor the fog covers. Lower it for separate patches with clear ground between them. Moving air is easiest to see there.") },
	{ K::GroundFogHeight, TX("Depth"), 8, 400, 0, "u", false, TX("How high the ground fog stands over the floor. It follows slopes, stairs and upper floors.") },
	{ K::GroundFogDetail, TX("Billows"), 0, 1, 2, "", false, TX("Rolling lumps in the top of the layer.") },
	{ K::GroundFogBillowSize, TX("Billow size"), 60, 1000, 0, "u", false, TX("How wide those lumps are. Big ones read as slow banks of fog.") },
	{ K::GroundFogSoftness, TX("Softness"), 0, 1, 2, "", false, TX("How gradually the fog fades upward. 0 is a defined sheet with a top surface. 1 thins all the way up from the floor, like mist.") },
	{ K::GroundFogWisps, TX("Wisps"), 0, 1, 2, "", false, TX("Tears the fog into thin streaks you can see through. The moving air bends them, so wakes drag them along.") },
	{ K::GroundFogWispSize, TX("Wisp size"), 8, 240, 0, "u", false, TX("How wide those streaks are.") },
	{ K::GroundFogStreak, TX("Streak"), 0, 1, 2, "", false, TX("How far the streaks stretch along the drift direction.") },
	{ K::GroundFogChurn, TX("Churn"), 0, 5, 2, "", false, TX("How fast the billows and wisps roll and change. It does not move the fog players pushed.") },
	{ K::GroundFogSun, TX("Sun on fog"), 0, 3, 2, "", false, TX("How bright the sun makes the fog. High values read as a white glow against fog in shade.") },
	{ K::GroundFogShade, TX("Shade brightness"), 0, 3, 2, "", false, TX("How bright the fog is where the sun does not reach it.") },
	{ K::GroundFogShadows, TX("Shadows"), 0, 1, 2, "", false, TX("How dark buildings and players make the fog where they block the sun. 0 lights all of it.") },
	{ K::GroundFogFlow, TX("Push"), 0, 3, 2, "", false, TX("How strongly players moving through the fog shove it aside. 0 leaves it undisturbed.") },
	{ K::GroundFogPushSize, TX("Push size"), 0.2f, 2, 2, "", false, TX("How wide the mark a player leaves in the fog is. Lower keeps it close around their legs; higher parts a wide circle.") },
	{ K::GroundFogRecovery, TX("Refill time"), 0.5f, 60, 1, "s", false, TX("Seconds a cleared trail takes to fill back in.") },
	{ K::GroundFogSwirl, TX("Swirl"), 0, 2, 2, "", false, TX("How much the wakes behind players curl into eddies.") },
	{ K::GroundFogWind, TX("Drift speed"), 0, 200, 0, "u/s", false, TX("How fast the fog drifts and carries the trails downwind.") },
	{ K::GroundFogWindAngle, TX("Drift direction"), 0, 360, 0, "\xC2\xB0", false, TX("Compass direction the fog drifts toward.") },
	{ K::Bloom, TX("Bloom"), 0, 2, 2, "", true, TX("Glow around bright areas.") },
	{ K::Saturation, TX("Saturation"), 0, 2, 2, "", false, TX("Colour intensity of the finished frame.") },
	{ K::Contrast, TX("Contrast"), 0.25f, 2, 2, "", false, TX("Tonal separation of the finished frame.") },
	{ K::Vignette, TX("Vignette"), 0, 1, 2, "", true, TX("Darkening toward the frame edges.") },
	{ K::Grain, TX("Film grain"), 0, 0.1f, 3, "", true, TX("Fine noise over the frame.") },
	{ K::Chromatic, TX("Chromatic shift"), 0, 4, 2, "", true, TX("Colour fringing toward the frame edges.") },
	{ K::Snow, TX("Snow coverage"), 0, 1, 2, "", true, TX("Snow on upward-facing surfaces, including players.") },
	{ K::SnowDepth, TX("Snow depth"), 0, 1, 2, "", false, TX("How deep the snow lies where it has drifted. Deep snow is parted by the players who walk through it; thin snow only takes their footprints.") },
	{ K::Sand, TX("Sand coverage"), 0, 1, 2, "", true, TX("Desert sand on outdoor ground and just inside doorways. Players leave tracks that fill back in; turn up Gusts to blow sand across the floor.") },
	{ K::SandDepth, TX("Sand depth"), 0, 1, 2, "", false, TX("How deep the sand lies where it has drifted. Deep sand takes recessed tracks that slump and blow back in with the wind.") },
	{ K::SandHarmonize, TX("Color harmonize"), 0, 1, 2, "", false, TX("0 keeps each sand texture\xE2\x80\x99s own color; 1 blends them all to one desert color.") },
	{ K::Tumbleweeds, TX("Tumbleweeds"), 0, 16, 0, "", true, TX("Dry tumbleweeds blown across the map by the wind. They roll around walls and bounce off players.") },
	{ K::Puddles, TX("Puddle coverage"), 0, 1, 2, "", true, TX("Standing water on flat ground.") },
	{ K::Wet, TX("Wetness"), 0, 1, 2, "", true, TX("Darkens and glosses surfaces as if rained on.") },
	{ K::RainTexture, TX("CS2 water beads"), 0, 2, 2, "", true, TX("Puts Counter-Strike\xE2\x80\x99s own beads of water on wet ground. Off keeps the plain wet film.") },
	{ K::Ripple, TX("Ripples"), 0, 2, 2, "", true, TX("Surface movement on the standing water.") },
	{ K::ReflectionRoughness, TX("Reflection roughness"), 0, 1, 2, "", false, TX("How sharp the wet-surface reflections are.") },
	{ K::MaskScale, TX("Patch scale"), 0.002f, 0.1f, 3, "", false, TX("Size of the coverage patches.") },
	{ K::SurfaceRadius, TX("Surface radius"), 0, 8000, 0, "u", true, TX("Limits the ground effects to a sphere. 0 covers the whole map.") },
	{ K::ParticleDetail, TX("Snowflake detail"), 0, 1, 2, "", false, TX("Shape detail on individual flakes.") },
	{ K::Turbulence, TX("Turbulence"), 0, 8, 2, "", true, TX("How much the precipitation tumbles as it falls.") },
	{ K::Gusts, TX("Gusts"), 0, 1, 2, "", true, TX("Visible wind: rain, snow, ash or sand sweeping across the ground. Works under Sand weather and over sandy ground on Clear.") },
	{ K::GustDensity, TX("Drift density"), 0, 2, 2, "", true, TX("How thick the snow, sand, ash or spray is that gusts blow along the ground. 1 is how the weather comes.") },
	{ K::GustHeight, TX("Drift height"), 0.25f, 2, 2, "", false, TX("How high the blown layer stands over the ground.") },
	{ K::GustWisps, TX("Drift wisps"), 0, 2, 2, "", false, TX("How much the blown layer is torn into wisps and clumps. 0 is an even sheet.") },
	{ K::GustFloor, TX("Floor drift"), 0, 2, 2, "", true, TX("Loose snow or sand blown over the ground where a gust carries it, and the rough patches a gust sweeps over wet ground.") },
	{ K::ParticleOpacity, TX("Opacity"), 0, 1, 2, "", false, TX("How solid each particle reads.") },
	{ K::Softness, TX("Soft intersections"), 0.1f, 64, 1, "", false, TX("Fades particles where they meet walls and floors, so they leave no hard edge.") },
	{ K::Streak, TX("Rain streak length"), 1, 50, 0, "", false, TX("How long each rain streak is drawn.") },
	{ K::ParticleLight, TX("Light response"), 0, 2, 2, "", false, TX("How much added lights light up rain and snow.") },
};

// The keys whose edit keeps dynamic lighting on (LIGHT_KEYS) and the ones that bring the sky (cs()).
const int kLightKeys[] = { K::MapLightPower, K::PlayerFill, K::FillLights, K::Ambient, K::SunAngle, K::LampAngle, K::ShadowSoftness,
	K::ContactShadows, K::Ao, K::SkyOcclusion, K::Bounce, K::BounceSteps, K::AutoExposure, K::ExposureBias };
const int kSkyKeys[] = { K::TimeOfDay, K::SunPath, K::SunHeight, K::SunPower, K::Haze, K::Stars, K::Moon, K::MoonPhase, K::MoonSize };

template <size_t N> bool In(const int (&set)[N], int key) {
	for (int k : set) if (k == key) return true;
	return false;
}

// The keys that mean "this pass is doing something", with the value that means it is not (PASS_NEUTRAL).
struct Neutral { const char* key; float off; };
const Neutral kPassNeutral[] = {
	{ "sky", 0 }, { "clouds", 0 }, { "storm", 0 },
	{ "relighting", 0 }, { "worldGi", 0 }, { "bakedSuppressed", 0 },
	{ "fogDensity", 0 }, { "groundFog", 0 },
	{ "snow", 0 }, { "sand", 0 }, { "tumbleweeds", 0 }, { "wet", 0 }, { "puddles", 0 },
	{ "bloom", 0 }, { "vignette", 0 }, { "grain", 0 }, { "chromatic", 0 },
	{ "saturation", 1 }, { "contrast", 1 },
};

bool PassOff(const char* key, float& off) {
	for (const Neutral& n : kPassNeutral)
		if (strcmp(n.key, key) == 0) { off = n.off; return true; }
	return false;
}

// The shipped defaults a card's Reset writes (CL_DEFAULT).
struct Default { const char* key; float v; };
const Default kDefaults[] = {
	{ "storm", 0 }, { "stormInterval", 9 }, { "stormStrength", 2 }, { "stormRadius", 1600 }, { "stormX", 0 }, { "stormY", 0 }, { "stormZ", 0 },
	{ "stormSeed", 13 }, { "stormHold", 0 },
	{ "sky", 0 }, { "clouds", 0 }, { "coverage", 0.55f }, { "density", 0.65f }, { "cloudBase", 1800 }, { "cloudDepth", 1200 },
	{ "cloudScale", 0.0008f }, { "windSpeed", 25 }, { "timeOfDay", 15.25f }, { "sunPath", 68.68f }, { "sunHeight", 60 }, { "hideMapClouds", 0 },
	{ "sunAzimuth", 135 }, { "sunElevation", 34.82f }, { "sunPower", 1 },
	{ "sunColorR", 1 }, { "sunColorG", 1 }, { "sunColorB", 1 },
	{ "haze", 0.4f }, { "stars", 0.3f },
	{ "moon", 1 }, { "moonAzimuth", 315 }, { "moonElevation", -30 }, { "moonPhase", 0.5f }, { "moonSize", 1.5f },
	{ "moonColorR", 0.75f }, { "moonColorG", 0.85f }, { "moonColorB", 1 }, { "cloudRain", 1 },
	{ "relighting", 0 }, { "relight", 0 }, { "ambient", 1 }, { "mapLightPower", 1 }, { "playerFill", 1.8f }, { "sunRelight", 0.6f },
	{ "bakedSuppressed", 0 }, { "bakedFill", 0.6f },
	{ "fillLights", 1 }, { "contactShadows", 1 }, { "shadowBias", 2 }, { "sunAngle", 0.53f }, { "lampAngle", 1 }, { "shadowSoftness", 1 },
	{ "worldGi", 0 }, { "bounce", 1 }, { "bounceSteps", 1 }, { "bounceSize", 2048 },
	{ "bounceX", 0 }, { "bounceY", 0 }, { "bounceZ", 0 }, { "bounceAlbedo", 0.55f }, { "sceneReflections", 0 }, { "ao", 1 }, { "skyOcclusion", 1 },
	{ "autoExposure", 1 }, { "exposureBias", 0 },
	{ "fogDensity", 0 }, { "fogStart", 0 }, { "fogHeight", 320 }, { "fogBase", 0 }, { "fogNoise", 0.4f }, { "fogRange", 4000 },
	{ "fogLightIntensity", 1 }, { "scatter", 0.45f },
	{ "lightShafts", 1 }, { "alyxFog", 0 }, { "localFogRadius", 0 },
	{ "groundFogColorR", 0.93f }, { "groundFogColorG", 0.91f }, { "groundFogColorB", 0.87f },
	{ "groundFog", 0 }, { "groundFogCoverage", 0.85f }, { "groundFogHeight", 56 }, { "groundFogDetail", 0.6f }, { "groundFogFlow", 1 },
	{ "groundFogRecovery", 8 }, { "groundFogSwirl", 0.8f }, { "groundFogWind", 12 }, { "groundFogWindAngle", 30 },
	{ "groundFogSoftness", 0.35f }, { "groundFogWisps", 0 }, { "groundFogWispSize", 36 }, { "groundFogStreak", 0.2f },
	{ "groundFogBillowSize", 220 }, { "groundFogChurn", 1 }, { "groundFogSun", 1 }, { "groundFogShade", 1 },
	{ "groundFogShadeR", 1 }, { "groundFogShadeG", 1 }, { "groundFogShadeB", 1 }, { "groundFogPushSize", 0.55f }, { "groundFogShadows", 1 },
	{ "rainTexture", 1 },
	{ "snow", 0 }, { "snowDepth", 0.5f }, { "snowProps", 1 }, { "sand", 0 }, { "sandDepth", 0.5f }, { "sandProps", 1 }, { "sandStyle", 0 },
	{ "sandHarmonize", 1 }, { "sandColorR", 0.62f }, { "sandColorG", 0.51f }, { "sandColorB", 0.34f }, { "tumbleweeds", 0 }, { "wet", 0 },
	{ "puddles", 0 }, { "puddleHeight", 128 }, { "puddleDepth", 24 }, { "surfaceRadius", 0 }, { "puddleNative", 0 },
	{ "maskScale", 0.02f }, { "ripple", 0.35f }, { "reflectionRoughness", 0.35f },
	{ "particleDetail", 1 }, { "turbulence", 1 }, { "gusts", 0 }, { "gustDensity", 1 }, { "gustHeight", 1 }, { "gustWisps", 1 }, { "gustFloor", 1 },
	{ "particleOpacity", 0.65f }, { "softness", 8 }, { "streak", 12 },
	{ "particleLight", 0.4f },
	{ "bloom", 0 }, { "bloomThreshold", 0.8f }, { "saturation", 1 }, { "contrast", 1 }, { "vignette", 0 }, { "grain", 0 },
	{ "chromatic", 0 },
};

float DefaultOf(const char* key) {
	for (const Default& d : kDefaults)
		if (strcmp(d.key, key) == 0) return d.v;
	return 0.0f;
}

int KeyIndex(const char* key) {
	for (int k = 0; k < LookModel::Count; ++k)
		if (strcmp(LookModel::KeyName(k), key) == 0) return k;
	return -1;
}

// A climate key's current value from the model, 0 when the model does not carry the key.
float Cur(const M& m, const char* key) {
	const int k = KeyIndex(key);
	return k >= 0 ? m.v[k] : 0.0f;
}

} // namespace

const Def& DefOf(int key) {
	for (const Def& d : kDefs)
		if (d.key == key) return d;
	static const Def none = { -1, "", 0, 1, 2, "", false, nullptr };
	return none;
}

Session& Local() {
	static Session s;
	return s;
}

const char* const kWeatherGroups[5] = { "config.look.wx.general", "config.look.wx.rain", "config.look.wx.snow",
	"config.look.wx.sand", "config.look.wx.storm" };

// ---------------------------------------------------------------------------------------------- commands

void Env(PanelCtx& c, const char* fmt, ...) {
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	c.act.Run("mirv_filmmaker environment %s", buf);
}

void Just::Set(const char* key, float v) {
	for (auto& kv : keys)
		if (kv.first == key) { kv.second = v; return; }
	keys.emplace_back(key, v);
}

bool Just::Has(const char* key, float& v) const {
	for (const auto& kv : keys)
		if (kv.first == key) { v = kv.second; return true; }
	return false;
}

bool AnyPassOn(const M& m, const Just* just) {
	float v = 0.0f;
	for (const Neutral& n : kPassNeutral) {
		const float cur = (just && just->Has(n.key, v)) ? v : Cur(m, n.key);
		if (std::fabs(cur - n.off) > 1e-4f) return true;
	}
	if (just && just->Has("weatherType", v)) return v != 0.0f;
	if (m.objectsEnabled > 0) return true;
	const float exposure = (just && just->Has("exposure", v)) ? v : m.exposure;
	if (std::fabs(exposure - 1.0f) > 1e-4f) return true;
	static const char* const tk[3] = { "tintR", "tintG", "tintB" };
	for (int i = 0; i < 3; ++i) {
		const float t = (just && just->Has(tk[i], v)) ? v : m.tint[i];
		if (std::fabs(t - 1.0f) > 1e-4f) return true;
	}
	return m.weather.type != 0;
}

void EnsureEnabled(PanelCtx& c) {
	if (!c.m.look.On(K::Enabled)) Env(c, "climate enabled 1");
}

void ReleaseIfIdle(PanelCtx& c, const Just* just) {
	if (!AnyPassOn(c.m.look, just)) {
		Env(c, "climate enabled 0");
		Env(c, "off");
	}
}

// ---------------------------------------------------------------------------------------------- rows

bool ValueRow(Column& col, const char* id, const Def& d, float cur, float& out, bool enabled) {
	float v = std::clamp(cur, d.min, d.max);
	SliderSpec spec;
	spec.min = d.min;
	spec.max = d.max;
	spec.step = CfgCam::StepOf(d.decimals);
	spec.fillFromZero = d.min < 0.0f && d.max > 0.0f;
	const char* text;
	if (d.offAtZero && d.min == 0.0f && cur <= d.min) text = T("Off");
	else if (d.format == Format::Clock) {
		const int mins = ((int)std::lround(cur * 60.0f) % 1440 + 1440) % 1440;
		text = Fmt("%02d:%02d", mins / 60, mins % 60);
	} else text = Fmt("%.*f%s", d.decimals, (double)cur, d.unit ? d.unit : "");
	const bool changed = SliderRow(id, col, T(d.label), v, spec, text, enabled);
	if (d.tip && *d.tip) Tooltip(T(d.tip));
	out = v;
	return changed;
}

bool Clim(PanelCtx& c, Column& col, int key, bool enabled) {
	const Def& d = DefOf(key);
	float v = 0.0f;
	ImGui::PushID(key);
	const bool changed = ValueRow(col, "cs", d, c.m.look.v[key], v, enabled);
	ImGui::PopID();
	if (!changed) return false;
	EnsureEnabled(c);
	if (In(kLightKeys, key) && !c.m.look.On(K::Relighting)) Env(c, "climate relighting 1");
	if (In(kSkyKeys, key) && !c.m.look.On(K::Sky)) Env(c, "climate sky 1");
	Env(c, "climate %s %s", LookModel::KeyName(key), NumQ(v, d.decimals));
	return true;
}

bool SwitchPress(Column& col, const char* id, const char* label, bool on, const char* tip, bool enabled) {
	bool v = on;
	const bool hit = SwitchRow(id, col, T(label), v, on ? T("On") : T("Off"), enabled);
	if (tip && *tip) Tooltip(T(tip));
	return hit;
}

bool ClimSwitch(PanelCtx& c, Column& col, const char* id, const char* label, int key, const char* tip) {
	const bool cur = c.m.look.On(key);
	if (!SwitchPress(col, id, label, cur, tip)) return false;
	const bool on = !cur;
	if (on) EnsureEnabled(c);
	Env(c, "climate %s %s", LookModel::KeyName(key), on ? "1" : "0");
	if (!on) {
		Just j;
		j.Set(LookModel::KeyName(key), 0.0f);
		ReleaseIfIdle(c, &j);
	}
	return true;
}

bool LightSwitch(PanelCtx& c, Column& col, const char* id, const char* label, int key, const char* tip) {
	const bool cur = c.m.look.On(key);
	if (!SwitchPress(col, id, label, cur, tip)) return false;
	EnsureEnabled(c);
	Env(c, "climate relighting 1");
	Env(c, "climate %s %s", LookModel::KeyName(key), cur ? "0" : "1");
	return true;
}

namespace {

ImU32 ColourOf(const float rgb01[3]) {
	auto ch = [](float v) { return (uint32_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
	return Rgb((ch(rgb01[0]) << 16) | (ch(rgb01[1]) << 8) | ch(rgb01[2]));
}

// The colour bar of a colour row: the label column, the colour across the control column, the hex in
// the value column. Returns true when it was pressed.
bool ColourBar(Column& col, const char* id, const char* label, ImU32 colour, const char* hex, bool open, const char* tip) {
	const Rect row = col.Row();
	const float lw = CfgCam::LabelWidth(label);
	CfgCam::RowCaption(row, label, true);
	const float vw = std::max(S(Metric::ValueW), TextSize(FontRole::Num, hex).x + S(4.0f));
	const Rect bar(row.min.x + lw + S(4.0f), row.Center().y - S(10.0f), row.max.x - vw - S(8.0f), row.Center().y + S(10.0f));
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(row.min, row.max), iid);
	bool hovered = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(row.min, row.max), iid, &hovered, &held);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	dl->AddRectFilled(bar.min, bar.max, colour, S(3.0f));
	dl->AddRect(bar.min, bar.max, open ? Fade(Acc().base, 0.6f) : (hovered ? Wash(0x66) : Wash(0x26)), S(3.0f), 0, 1.0f);
	TextIn(dl, FontRole::Num, Rect(row.max.x - vw, row.min.y, row.max.x, row.max.y), Ink::Strong, hex, 1.0f);
	if (tip && *tip) Tooltip(T(tip));
	return pressed;
}

} // namespace

bool Channels(Column& col, const char* id, int rgb[3]) {
	static const char* const names[3] = { TX("Red"), TX("Green"), TX("Blue") };
	bool moved = false;
	ImGui::PushID(id);
	for (int i = 0; i < 3; ++i) {
		const Def d = { -1, names[i], 0, 255, 0, "", false, nullptr };
		float v = 0.0f;
		ImGui::PushID(i);
		if (ValueRow(col, "ch", d, (float)rgb[i], v)) {
			rgb[i] = (int)std::lround(v);
			moved = true;
		}
		ImGui::PopID();
	}
	ImGui::PopID();
	return moved;
}

bool Colour(Column& col, const char* id, const char* label, const float cur[3], float scale, float out[3], const char* tip) {
	// Which colour rows are open: this session only, like the Panorama picker.
	static std::unordered_map<std::string, bool> opened;
	bool& open = opened[id];
	float unit[3];
	int rgb[3];
	for (int i = 0; i < 3; ++i) {
		unit[i] = std::clamp(cur[i] / (scale > 0.0f ? scale : 1.0f), 0.0f, 1.0f);
		rgb[i] = (int)std::lround(unit[i] * 255.0f);
	}
	ImGui::PushID(id);
	if (ColourBar(col, "bar", T(label), ColourOf(unit), Fmt("#%02X%02X%02X", rgb[0], rgb[1], rgb[2]), open, tip)) open = !open;
	bool moved = false;
	if (open && Channels(col, "rgb", rgb)) {
		// The Panorama picker wrote v / 255 * max, to four decimals.
		for (int i = 0; i < 3; ++i) out[i] = (float)rgb[i] / 255.0f * scale;
		moved = true;
	}
	ImGui::PopID();
	return moved;
}

void SubHead(Column& col, const char* title) {
	col.Gap(6.0f);
	const Rect r = col.Take(20.0f);
	Caption(ImGui::GetWindowDrawList(), ImVec2(r.min.x, r.Center().y - TextSize(FontRole::Caption, "A").y * 0.5f), Ink::Faint, title);
	col.Gap(2.0f);
}

void Status(Column& col, const char* text, ImU32 color) {
	if (text && *text) NoteRow(col, text, color);
	else col.Gap(Metric::RowH * 0.5f);
}

int ActionPick(Column& col, const char* id, const char* label, const char* const* names, int n, const char* tip) {
	return CfgCam::PickRow(col, id, label, names, n, -1, T(kChoose), true, tip);
}

int ButtonRow(Column& col, const char* id, const char* label, const char* const* labels, int n, const bool* on,
	const bool* enabled, const char* const* tips) {
	const Rect row = col.Row(Surf().controlH);
	const float lw = (label && *label) ? CfgCam::LabelWidth(label) : 0.0f;
	if (label && *label) CfgCam::RowCaption(row, label, true);
	const float gap = S(6.0f);
	const float avail = row.max.x - (row.min.x + lw) - gap * (float)(n - 1);
	float need = 0.0f;
	for (int i = 0; i < n; ++i) need += ButtonWidth(labels[i]);
	int pressed = -1;
	float x = row.min.x + lw;
	ImGui::PushID(id);
	for (int i = 0; i < n; ++i) {
		const float w = need > 0.0f ? std::max(ButtonWidth(labels[i]), avail * ButtonWidth(labels[i]) / need) : avail / (float)n;
		ImGui::PushID(i);
		if (Button("b", Rect(x, row.min.y, x + w, row.max.y), labels[i], (on && on[i]) ? ButtonKind::Primary : ButtonKind::Plain,
			!enabled || enabled[i]))
			pressed = i;
		if (tips && tips[i] && *tips[i]) Tooltip(tips[i]);
		ImGui::PopID();
		x += w + gap;
	}
	ImGui::PopID();
	return pressed;
}

int TintRow(Column& col, const char* id, const char* label, const Tint* tints, int n, int selected, const int custom[3]) {
	ImU32 colours[16];
	const char* names[16];
	const int count = std::min(n, 15);
	for (int i = 0; i < count; ++i) {
		// Default shows the field (no tint); the others their colour.
		colours[i] = i == 0 ? Surf().field : Rgb(tints[i].rgb);
		names[i] = T(tints[i].name);
	}
	colours[count] = Rgb(((uint32_t)std::clamp(custom[0], 0, 255) << 16) | ((uint32_t)std::clamp(custom[1], 0, 255) << 8)
		| (uint32_t)std::clamp(custom[2], 0, 255));
	names[count] = T("Custom");
	return CfgCam::Swatches(col, id, label, colours, names, count + 1, selected);
}

// ---------------------------------------------------------------------------------------------- resets

namespace {

const char* const kSkyKeysReset[] = { "sky", "haze", "stars", "timeOfDay", "sunPath", "sunHeight", "sunPower",
	"sunColorR", "sunColorG", "sunColorB",
	"moon", "moonPhase", "moonSize", "moonColorR", "moonColorG", "moonColorB",
	"clouds", "coverage", "density", "cloudBase", "cloudDepth", "cloudScale", "windSpeed", "cloudRain", "hideMapClouds" };
const char* const kLightKeysReset[] = { "relighting", "relight", "worldGi", "bakedSuppressed", "sceneReflections",
	"mapLightPower", "playerFill", "fillLights", "ambient", "sunRelight", "bakedFill", "contactShadows",
	"shadowBias", "sunAngle", "lampAngle", "shadowSoftness", "bounce", "bounceSteps",
	"bounceSize", "bounceX", "bounceY", "bounceZ", "bounceAlbedo",
	"ao", "skyOcclusion", "autoExposure", "exposureBias" };
const char* const kFogKeysReset[] = { "fogDensity", "fogStart", "fogBase", "fogHeight", "fogNoise", "fogRange", "fogLightIntensity", "scatter",
	"lightShafts", "alyxFog",
	"localFogRadius", "groundFog", "groundFogCoverage", "groundFogHeight", "groundFogDetail", "groundFogFlow",
	"groundFogRecovery", "groundFogSwirl", "groundFogWind", "groundFogWindAngle",
	"groundFogColorR", "groundFogColorG", "groundFogColorB", "groundFogSoftness", "groundFogWisps", "groundFogWispSize",
	"groundFogStreak", "groundFogBillowSize", "groundFogChurn", "groundFogSun", "groundFogShade",
	"groundFogShadeR", "groundFogShadeG", "groundFogShadeB", "groundFogPushSize", "groundFogShadows" };
const char* const kGradeKeysReset[] = { "bloom", "bloomThreshold", "vignette", "saturation", "contrast", "grain", "chromatic" };
const char* const kWeatherKeysReset[] = { "particleDetail", "turbulence", "gusts", "gustDensity", "gustHeight", "gustWisps", "gustFloor",
	"particleOpacity", "softness", "streak", "particleLight",
	"storm", "stormInterval", "stormStrength", "stormRadius", "stormX", "stormY", "stormZ",
	"stormSeed", "stormHold",
	"snow", "snowDepth", "snowProps", "sand", "sandDepth", "sandProps", "sandStyle", "sandHarmonize", "sandColorR", "sandColorG", "sandColorB",
	"tumbleweeds", "wet", "puddles", "ripple", "puddleHeight", "puddleDepth", "maskScale", "surfaceRadius",
	"reflectionRoughness", "puddleNative", "rainTexture" };

template <size_t N> bool Contains(const char* const (&keys)[N], const char* key) {
	for (const char* k : keys) if (strcmp(k, key) == 0) return true;
	return false;
}

// envResetCmds' first phase: the keys that ARE passes go to their neutral.
template <size_t N> void ResetOff(PanelCtx& c, const char* const (&keys)[N]) {
	float off = 0.0f;
	for (const char* k : keys)
		if (PassOff(k, off)) Env(c, "climate %s %s", k, NumG(off));
}

// The defaults, then the off writes again (sun default writes couple sky and lighting on).
template <size_t N> void ResetDefaults(PanelCtx& c, const char* const (&keys)[N]) {
	for (const char* k : keys) Env(c, "climate %s %s", k, NumG(DefaultOf(k)));
	ResetOff(c, keys);
}

// envPassResetters: a reset that covers one of a pass switch's keys drops that switch's memo.
template <size_t N> void DropMemos(const char* const (&keys)[N]) {
	Session& s = Local();
	if (Contains(keys, "sky") || Contains(keys, "clouds") || Contains(keys, "relighting")) s.skyMemo = false;
	if (Contains(keys, "fogDensity") || Contains(keys, "lightShafts")) s.fogMemo = false;
}

// envAfterReset: never enables the renderer; counts the pending writes before deciding whether the
// last pass is off.
template <size_t N> void AfterReset(PanelCtx& c, const char* const (&keys)[N], const Just* extra) {
	DropMemos(keys);
	Just just;
	for (const char* k : keys) just.Set(k, DefaultOf(k));
	if (extra)
		for (const auto& kv : extra->keys) just.Set(kv.first.c_str(), kv.second);
	if (Contains(keys, "timeOfDay") && !Contains(keys, "relighting")) {
		const float r = c.m.look.v[K::Relighting];
		just.Set("relighting", r);
		Env(c, "climate relighting %s", NumG(r));
	}
	if (!c.m.look.sceneOn) {
		Env(c, "climate enabled 0");
		Env(c, "off");
	} else ReleaseIfIdle(c, &just);
}

void SceneDefaults(PanelCtx& c, const char* const* keys, int n) {
	for (int i = 0; i < n; ++i) {
		const float v = (strncmp(keys[i], "fog", 3) == 0) ? (keys[i][3] == 'R' ? 0.45f : keys[i][3] == 'G' ? 0.5f : 0.6f) : 1.0f;
		c.act.Run("mirv_filmmaker environment set %s %s", keys[i], NumG(v));
	}
}

} // namespace

void ResetSky(PanelCtx& c) {
	ResetOff(c, kSkyKeysReset);
	ResetDefaults(c, kSkyKeysReset);
	AfterReset(c, kSkyKeysReset, nullptr);
}

void ResetLighting(PanelCtx& c) {
	ResetOff(c, kLightKeysReset);
	ResetDefaults(c, kLightKeysReset);
	AfterReset(c, kLightKeysReset, nullptr);
}

void ResetFog(PanelCtx& c) {
	ResetOff(c, kFogKeysReset);
	ResetDefaults(c, kFogKeysReset);
	static const char* const scene[] = { "fogR", "fogG", "fogB" };
	SceneDefaults(c, scene, 3);
	AfterReset(c, kFogKeysReset, nullptr);
}

void ResetLooks(PanelCtx& c) {
	ResetOff(c, kGradeKeysReset);
	ResetDefaults(c, kGradeKeysReset);
	static const char* const scene[] = { "exposure", "tintR", "tintG", "tintB" };
	SceneDefaults(c, scene, 4);
	Just extra;
	extra.Set("exposure", 1.0f);
	extra.Set("tintR", 1.0f);
	extra.Set("tintG", 1.0f);
	extra.Set("tintB", 1.0f);
	AfterReset(c, kGradeKeysReset, &extra);
}

void ResetWeather(PanelCtx& c) {
	// Weather's own "off" is the Clear type, which the first command already does.
	ResetOff(c, kWeatherKeysReset);
	c.act.Run("mirv_filmmaker environment weather clear");
	c.act.Run("mirv_filmmaker environment weather set count 1800");
	c.act.Run("mirv_filmmaker environment weather set speed 600");
	c.act.Run("mirv_filmmaker environment weather set size 1");
	c.act.Run("mirv_filmmaker environment weather set windX 40");
	c.act.Run("mirv_filmmaker environment weather set windY 0");
	c.act.Run("mirv_filmmaker environment weather set radius 900");
	c.act.Run("mirv_filmmaker environment weather set height 900");
	c.act.Run("mirv_filmmaker environment weather set follow 1");
	c.act.Run("mirv_filmmaker environment weather set shelter 1");
	c.act.Run("mirv_filmmaker props wind 0");
	ResetDefaults(c, kWeatherKeysReset);
	Just extra;
	extra.Set("weatherType", 0.0f);
	AfterReset(c, kWeatherKeysReset, &extra);
	Local().weatherMemo = false;
	Local().weatherArmed = false;
}

void ResetSunExposure(PanelCtx& c) {
	c.act.Run("mirv_filmmaker world exposure auto quiet");
	c.act.Run("mirv_filmmaker world light reset");
	c.act.Run("mirv_filmmaker world sun reset");
	c.act.Run("mirv_filmmaker world shadows reset");
	c.act.Run("mirv_filmmaker world customshadow reset");
}

void ResetSkyboxClouds(PanelCtx& c) {
	c.act.Run("mirv_filmmaker world sky default");
	c.act.Run("mirv_filmmaker world skyorient reset");
	c.act.Run("mirv_sky color default");
	c.act.Run("mirv_filmmaker world clouds reset");
	c.act.Run("mirv_sky clouds color default");
}

void ResetEventFx(PanelCtx& c) { c.act.Run("mirv_filmmaker eventfx reset"); }

void ResetAll(PanelCtx& c) {
	// `reset environment`, not `reset all`: this tab only. LOOK also holds CS2's own sun, exposure,
	// skybox and clouds and Event FX, so their resets go too; the MAP card's own reset goes as well.
	c.act.Run("mirv_filmmaker environment reset environment");
	c.act.Run("mirv_relight lighteditor off");
	c.act.Run("mirv_relight lights reset");
	c.act.Run("mirv_relight off");
	c.act.Run("mirv_filmmaker props clear");
	c.act.Run("mirv_filmmaker props wind 0");
	c.act.Run("mirv_filmmaker effects reset look");
	c.act.Run("mirv_filmmaker eventfx reset");
	c.act.Run("mirv_filmmaker altenv reset");
	// The local half: what never mirrors back from C++.
	Session& s = Local();
	s.presetName[0] = 0;
	s.presetNameSeeded = false;
	s.weatherMemo = false;
	s.skyMemo = false;
	s.fogMemo = false;
	s.sunCustomOpen = false;
	s.skyTintActive = 0;
	s.skyTintBrightness = 255.0f;
	s.skyCustomOpen = false;
	s.cloudCustomOpen = false;
	s.cloudsHidden = false;
	s.cloudDensityBeforeHide = 1.0f;
	s.skyPendingDelete.clear();
	s.resetArmed = false;
}

// ---------------------------------------------------------------------------------------------- the pass switches

namespace {

struct PassKey { int key; float off, restore; bool counts; };
// keys: [[climateKey, offValue, restoreValue], ...]; counts: whether the key being non-neutral means the
// card is on (contactShadows, clouds, worldGi and the keys that ride along do not).
const PassKey kSkyPass[3] = { { K::Sky, 0, 1, true }, { K::Clouds, 0, 1, false }, { K::Relighting, 0, 1, false } };
const PassKey kFogPass[2] = { { K::FogDensity, 0, 0.05f, true }, { K::LightShafts, 0, 1, false } };

void PassKeys(Pass p, const PassKey*& keys, int& n, bool*& memo, float*& vals) {
	Session& s = Local();
	if (p == Pass::Sky) { keys = kSkyPass; n = 3; memo = &s.skyMemo; vals = s.skyVals; }
	else { keys = kFogPass; n = 2; memo = &s.fogMemo; vals = s.fogVals; }
}

void PassTurnOn(PanelCtx& c, Pass p) {
	const M& m = c.m.look;
	const PassKey* keys; int n; bool* memo; float* vals;
	PassKeys(p, keys, n, memo, vals);
	EnsureEnabled(c);
	float v[3];
	bool anyOn = false;
	for (int j = 0; j < n; ++j) {
		const int k = keys[j].key;
		v[j] = *memo ? vals[j] : (m.hasHeld[k] ? m.held[k] : keys[j].off);
		if (keys[j].counts && std::fabs(v[j] - keys[j].off) > 1e-4f) anyOn = true;
	}
	for (int j = 0; j < n; ++j) Env(c, "climate %s %s", LookModel::KeyName(keys[j].key), NumG(anyOn ? v[j] : keys[j].restore));
}

} // namespace

bool PassOn(const M& m, Pass p) {
	if (!m.On(K::Enabled)) return false;
	const PassKey* keys; int n; bool* memo; float* vals;
	PassKeys(p, keys, n, memo, vals);
	for (int i = 0; i < n; ++i)
		if (keys[i].counts && std::fabs(m.v[keys[i].key] - keys[i].off) > 1e-4f) return true;
	return false;
}

void PassToggle(PanelCtx& c, Pass p) {
	const M& m = c.m.look;
	const PassKey* keys; int n; bool* memo; float* vals;
	PassKeys(p, keys, n, memo, vals);
	if (PassOn(m, p)) {
		*memo = true;
		for (int i = 0; i < n; ++i) vals[i] = m.v[keys[i].key];
		// pass-off, not `climate <key> <neutral>`: the backend keeps each value in `held`.
		std::string pairs;
		Just justOff;
		for (int i = 0; i < n; ++i) {
			if (!pairs.empty()) pairs += ' ';
			pairs += LookModel::KeyName(keys[i].key);
			pairs += ' ';
			pairs += NumG(keys[i].off);
			justOff.Set(LookModel::KeyName(keys[i].key), keys[i].off);
		}
		Env(c, "pass-off %s", pairs.c_str());
		ReleaseIfIdle(c, &justOff);
		return;
	}
	// The first switch-on of each game session warns first (the author's words, verbatim).
	if (p == Pass::Sky && !Local().skyWarned) {
		Local().skyWarnOpen = true;
		return;
	}
	PassTurnOn(c, p);
}

void SkyWarn(PanelCtx& c, Column& col) {
	Session& s = Local();
	if (!s.skyWarnOpen) return;
	NoteRow(col, T("This mode is very experimental and buggy and laggy as fuck. I might fix it."), Ink::Warn);
	static const char* labels[2];
	labels[0] = T("Turn on anyway");
	labels[1] = T("Cancel");
	const int hit = ButtonRow(col, "skywarn", nullptr, labels, 2);
	if (hit == 0) {
		s.skyWarned = true;
		s.skyWarnOpen = false;
		PassTurnOn(c, Pass::Sky);
	} else if (hit == 1) s.skyWarnOpen = false;
	col.Gap(6.0f);
}

// ---------------------------------------------------------------------------------------------- weather

namespace {

const char* const kWeatherWords[8] = { "clear", "rain", "snow", "ash", "embers", "motes", "smoke", "sand" };
const int kGroundKeys[6] = { K::Snow, K::Sand, K::Tumbleweeds, K::Wet, K::Puddles, K::Storm };

bool Sandstorm(const M& m) {
	return m.weather.type == 7 && m.On(K::Enabled) && m.v[K::GroundFog] > 0.15f && m.v[K::FogDensity] > 0.35f;
}

} // namespace

bool WeatherOn(const M& m) {
	if (Local().weatherArmed || m.weather.type != 0) return true;
	if (!m.On(K::Enabled)) return false;
	for (int k : kGroundKeys)
		if (m.v[k] > 0.0f) return true;
	return false;
}

void WeatherToggle(PanelCtx& c) {
	const M& m = c.m.look;
	Session& s = Local();
	if (WeatherOn(m)) {
		s.weatherMemo = true;
		s.weatherMemoType = Sandstorm(m) ? "sandstorm" : ((m.weather.type >= 0 && m.weather.type < 8) ? kWeatherWords[m.weather.type] : "clear");
		for (int i = 0; i < 6; ++i) s.weatherMemoVals[i] = m.v[kGroundKeys[i]];
		s.weatherArmed = false;
		// Held by the backend (pass-off), so the weather and its ground come back after a restart too.
		Env(c, "pass-off weatherType 0 snow 0 sand 0 tumbleweeds 0 wet 0 puddles 0 storm 0");
		Just j;
		j.Set("weatherType", 0); j.Set("snow", 0); j.Set("sand", 0); j.Set("tumbleweeds", 0);
		j.Set("wet", 0); j.Set("puddles", 0); j.Set("storm", 0);
		ReleaseIfIdle(c, &j);
		return;
	}
	auto held = [&](int k) { return m.hasHeld[k] ? m.held[k] : 0.0f; };
	bool anyHeld = m.heldWeatherType != 0;
	for (int k : kGroundKeys) anyHeld = anyHeld || held(k) != 0.0f;
	if (anyHeld) {
		EnsureEnabled(c);
		// By number, not by name: `weather rain` re-applies the rain preset's count and speed.
		if (m.heldWeatherType) Env(c, "weather set type %d", m.heldWeatherType);
		Env(c, "climate snow %s", NumG(held(K::Snow)));
		Env(c, "climate sand %s", NumG(held(K::Sand)));
		Env(c, "climate tumbleweeds %s", NumG(held(K::Tumbleweeds)));
		Env(c, "climate wet %s", NumG(held(K::Wet)));
		Env(c, "climate puddles %s", NumG(held(K::Puddles)));
		Env(c, "climate storm %s", NumG(held(K::Storm)));
		return;
	}
	bool memoEmpty = !s.weatherMemo || s.weatherMemoType == "clear";
	if (s.weatherMemo)
		for (float v : s.weatherMemoVals) memoEmpty = memoEmpty && v == 0.0f;
	if (memoEmpty) {
		s.weatherArmed = true; // on, clear: pick a weather or a ground coating from here
		EnsureEnabled(c);
		return;
	}
	EnsureEnabled(c);
	if (s.weatherMemoType != "clear") Env(c, "weather %s", s.weatherMemoType.c_str());
	Env(c, "climate snow %s", NumG(s.weatherMemoVals[0]));
	Env(c, "climate sand %s", NumG(s.weatherMemoVals[1]));
	Env(c, "climate tumbleweeds %s", NumG(s.weatherMemoVals[2]));
	Env(c, "climate wet %s", NumG(s.weatherMemoVals[3]));
	Env(c, "climate puddles %s", NumG(s.weatherMemoVals[4]));
	Env(c, "climate storm %s", NumG(s.weatherMemoVals[5]));
}

void ChooseWeather(PanelCtx& c, const char* word) {
	EnsureEnabled(c);
	Env(c, "weather %s", word);
	// Picking a type turns the card to that type's settings (UI audit C7).
	int group = -1;
	if (!strcmp(word, "clear") || !strcmp(word, "ash")) group = 0;
	else if (!strcmp(word, "rain")) group = 1;
	else if (!strcmp(word, "snow")) group = 2;
	else if (!strcmp(word, "sand") || !strcmp(word, "sandstorm")) group = 3;
	if (group >= 0) {
		ShowGroup(c, kWeatherGroups[group]);
	}
}

// ---------------------------------------------------------------------------------------------- summaries

std::string PresetsSummary(const M& m) {
	std::string s = m.presetSaved.empty() ? T("Unsaved scene") : m.presetSaved;
	if (m.presetDirty) s += kDot + std::string(T("modified"));
	return s;
}

std::string LooksSummary(const M& m) {
	return TF("Exposure {0} \xC2\xB7 saturation {1}", Fmt("%.2f", (double)m.exposure), Fmt("%.2f", (double)m.v[K::Saturation]));
}

std::string SkySummary(const M& m) {
	if (!(m.On(K::Enabled) && (m.On(K::Sky) || m.On(K::Clouds)))) return T("Map sky");
	std::string s;
	if (m.On(K::Sky)) {
		const int mins = ((int)std::lround(m.v[K::TimeOfDay] * 60.0f) % 1440 + 1440) % 1440;
		s = Fmt("%02d:%02d", mins / 60, mins % 60);
		if (m.v[K::SunElevation] >= 0.0f) s += kDot + std::string(TF("sun {0}\xC2\xB0", (int)std::lround(m.v[K::SunElevation])));
		else if (m.v[K::MoonElevation] > 0.0f && m.v[K::Moon] > 0.0f) s += kDot + std::string(T("moon up"));
		else s += kDot + std::string(T("night"));
	} else s = T("Map sky");
	if (m.On(K::Clouds)) s += kDot + std::string(T("clouds"));
	return s;
}

std::string LightingSummary(const M& m) {
	if (m.sceneOn && m.On(K::Enabled) && m.On(K::Relighting))
		return m.On(K::ContactShadows) ? T("Dynamic lighting \xC2\xB7 shadows on") : T("Dynamic lighting \xC2\xB7 shadows off");
	return T("Map lighting");
}

std::string FogSummary(const M& m) {
	std::string s;
	const bool en = m.On(K::Enabled);
	auto add = [&](const char* part) { if (!s.empty()) s += kDot; s += part; };
	if (en && m.v[K::FogDensity] > 0.0f)
		add(m.On(K::AlyxFog) ? TF("Alyx {0}", Fmt("%.2f", (double)m.v[K::FogDensity])) : TF("Height {0}", Fmt("%.2f", (double)m.v[K::FogDensity])));
	if (en && m.v[K::GroundFog] > 0.0f) add(TF("ground {0}", Fmt("%.2f", (double)m.v[K::GroundFog])));
	if (!s.empty() && m.On(K::LightShafts)) add(T("shafts"));
	return s.empty() ? std::string(T("Off")) : s;
}

std::string WeatherSummary(const M& m) {
	static const char* const shown[8] = { TX("Clear##weather"), TX("Rain"), TX("Snow"), TX("Ash"), TX("Embers"), TX("Motes"), TX("Smoke"), TX("Sand") };
	const bool en = m.On(K::Enabled);
	std::string s;
	auto add = [&](const std::string& part) { if (!s.empty()) s += kDot; s += part; };
	if (m.weather.type > 0 && m.weather.type < 8)
		add(std::string(Sandstorm(m) ? T("Sandstorm") : T(shown[m.weather.type])) + kDot + Fmt("%d%%", (int)std::lround(m.weather.count / 60.0f)));
	if (en && (m.v[K::Wet] > 0.0f || m.v[K::Puddles] > 0.0f || m.v[K::Snow] > 0.0f || m.v[K::Sand] > 0.0f)) add(T("ground response"));
	if (en && m.v[K::Tumbleweeds] > 0.0f) {
		const int n = (int)std::lround(m.v[K::Tumbleweeds]);
		add(TN(n, "{0} tumbleweed", "{0} tumbleweeds"));
	}
	if (en && m.On(K::Storm))
		add(m.On(K::StormHold) ? T("held strike") : TF("lightning every {0}s", NumG(m.v[K::StormInterval] > 0.0f ? m.v[K::StormInterval] : 9.0f)));
	return s.empty() ? std::string(T("Off")) : s;
}

std::string EventFxSummary(const M& m) {
	if (!m.eventFx.on) return T("Off");
	int armed = 0;
	for (const auto& p : m.eventFx.presets) armed += p.enabled ? 1 : 0;
	return TF("{0} armed", armed);
}

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
