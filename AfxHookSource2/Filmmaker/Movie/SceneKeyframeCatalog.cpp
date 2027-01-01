#include "SceneKeyframeCatalog.h"
#include "../Environment/EnvironmentWorld.h"
#include "../Environment/EnvironmentClimateMath.h"
#include "../Lens/LensFxMath.h"
#include <algorithm>
#include <iterator>
#include <map>
#include <unordered_map>
// TX marks English text the native UI translates later (Ui/UiText.h); the localization catalog reads
// these literals from this file, so every label and group title below is a key of the language tables.
#ifndef TX
#define TX(s) s
#endif
namespace Filmmaker::SceneKeys {
namespace {
// THE NAME IS WHAT THE KEY CHANGES. Each one is the label of the CONFIG control that edits the
// same value, prefixed where the bare CONFIG label only makes sense inside its page (CONFIG's
// LIGHTING > Sun "Rotate" is "Sun rotate" here, its SKY > Sun & sky "Azimuth" is "Sun azimuth").
// Values with no CONFIG control are named for what they drive. This used to be generated from
// the field id, which produced "Sun Position yaw", "Smoke Tint · T" and "Sky Targets · fog", and
// the inspector then patched a few of those back in JS -- so the graph and the inspector named
// the same strip differently. This table is the one source for both. Every catalog id must have
// an entry: SceneKeyframeTrackTests rejects a label that is still just its id.
const std::map<std::string, std::string>& Names() {
    static const std::map<std::string, std::string> names = {
        // CONFIG > EFFECTS > LIGHTING
        {"exposure", TX("Exposure")}, {"lightColor", TX("Sun colour")}, {"lightAmount", TX("Sun tint amount")},
        {"lightUniform", TX("Sun disc colour only")},
        {"lightDirection.yaw", TX("Sun rotate")}, {"lightDirection.pitch", TX("Sun tilt")},
        {"sunPositionOverride", TX("Custom sun position")},
        {"sunPosition.yaw", TX("Custom sun azimuth")}, {"sunPosition.pitch", TX("Custom sun elevation")},
        {"sunSize", TX("Sun disc size")}, {"sunBrightness", TX("Sun disc brightness")}, {"sunGlow", TX("Sun glow")},
        {"sunGlowSize", TX("Sun bloom size")}, {"sunVisible", TX("Sun visible")},
        // CONFIG > EFFECTS > WEATHER & SKY
        {"sky", TX("Skybox")}, {"skyDirection.yaw", TX("Skybox rotate")}, {"skyDirection.pitch", TX("Skybox tilt")},
        {"skyMirror", TX("Skybox flip L/R")},
        {"skyTargets.sky", TX("Orient skybox")}, {"skyTargets.fog", TX("Orient fog / smoke")},
        {"skyTint", TX("Sky tint on")}, {"skyColor", TX("Sky tint colour")},
        {"cloudTint", TX("Cloud colour on")}, {"cloudColor", TX("Cloud colour")}, {"cloudsVisible", TX("Clouds visible")},
        {"cloudDensity", TX("Cloud density")}, {"cloudBrightness", TX("Cloud brightness")}, {"cloudSize", TX("Cloud size")},
        {"cloudDrift", TX("Cloud drift speed")},
        // CONFIG > EFFECTS > ATMOSPHERE (World tint writes one colour per surface category)
        {"worldTint.world", TX("World tint on")}, {"worldTint.props", TX("Prop tint on")},
        {"worldTint.sunclouds", TX("Sun/cloud tint on")}, {"worldTint.effects", TX("Effects tint on")},
        {"worldColors.world", TX("World tint colour")}, {"worldColors.props", TX("Prop tint colour")},
        {"worldColors.sunclouds", TX("Sun/cloud tint colour")}, {"worldColors.effects", TX("Effects tint colour")},
        {"worldStrength", TX("Tint strength")},
        {"smokeTint.T", TX("T smoke tint on")}, {"smokeTint.CT", TX("CT smoke tint on")},
        {"smokeColors.T", TX("T smoke colour")}, {"smokeColors.CT", TX("CT smoke colour")},
        // CONFIG > ENVIRONMENT > LOOKS
        {"env.exposure", TX("Exposure")}, {"env.saturation", TX("Saturation")}, {"env.contrast", TX("Contrast")},
        {"env.tint", TX("Scene tint")}, {"env.bloom", TX("Bloom")}, {"env.bloomThreshold", TX("Bloom threshold")},
        {"env.vignette", TX("Vignette")}, {"env.grain", TX("Film grain")}, {"env.chromatic", TX("Chromatic shift")},
        // CONFIG > ENVIRONMENT > SKY
        {"env.sky", TX("Procedural sky")}, {"env.timeOfDay", TX("Time of day")}, {"env.sunPath", TX("Sun direction")}, {"env.sunHeight", TX("Sun height")},
        {"env.sunAzimuth", TX("Sun azimuth")}, {"env.sunElevation", TX("Sun elevation")},
        {"env.sunPower", TX("Sun brightness")}, {"env.haze", TX("Horizon haze")}, {"env.stars", TX("Stars at night")},
        {"env.clouds", TX("Clouds")}, {"env.coverage", TX("Cloud coverage")}, {"env.density", TX("Cloud density")},
        {"env.cloudBase", TX("Cloud base height")}, {"env.cloudDepth", TX("Cloud layer depth")},
        {"env.cloudScale", TX("Cloud detail scale")}, {"env.windSpeed", TX("Cloud wind speed")},
        {"env.sunColor", TX("Sun colour")}, {"env.moon", TX("Moon brightness")}, {"env.moonPhase", TX("Moon phase")},
        {"env.moonSize", TX("Moon size")}, {"env.moonColor", TX("Moon colour")}, {"env.hideMapClouds", TX("Hide map clouds")},
        {"env.cloudRain", TX("Cloud rain darkening")},
        // CONFIG > ENVIRONMENT > LIGHTING
        {"env.enabled", TX("Environment on")}, {"env.ambient", TX("Ambient light")}, {"env.sunRelight", TX("Surface sunlight")},
        {"env.sunAngle", TX("Sun size (shadows)")}, {"env.bakedFill", TX("Unbaked fill")},
        {"env.mapLightPower", TX("Map light power")}, {"env.playerFill", TX("Player fill")}, {"env.bounce", TX("Bounce intensity")},
        {"env.lampAngle", TX("Light source angle")}, {"env.shadowSoftness", TX("Shadow softness")},
        {"env.exposureBias", TX("Exposure bias")},
        // CONFIG > ENVIRONMENT > FOG
        {"env.fogDensity", TX("Fog density")}, {"env.fogColor", TX("Fog colour")}, {"env.fogStart", TX("Fog start distance")},
        {"env.fogHeight", TX("Fog height")}, {"env.fogNoise", TX("Fog variation")}, {"env.fogBase", TX("Fog base height")},
        {"env.fogRange", TX("Fog ray distance")}, {"env.fogLightIntensity", TX("Fog light intensity")}, {"env.scatter", TX("Fog forward scatter")}, {"env.lightShafts", TX("Light shafts")},
        {"env.alyxFog", TX("Half-Life: Alyx fog")},
        {"env.localFogRadius", TX("Local fog radius")},
        {"env.fogX", TX("Local fog centre X")}, {"env.fogY", TX("Local fog centre Y")}, {"env.fogZ", TX("Local fog centre Z")},
        {"env.groundFog", TX("Ground fog density")}, {"env.groundFogCoverage", TX("Ground fog coverage")}, {"env.groundFogHeight", TX("Ground fog depth")},
        {"env.groundFogDetail", TX("Ground fog billows")}, {"env.groundFogFlow", TX("Ground fog push")},
        {"env.groundFogRecovery", TX("Ground fog refill time")}, {"env.groundFogSwirl", TX("Ground fog swirl")},
        {"env.groundFogWind", TX("Ground fog drift speed")}, {"env.groundFogWindAngle", TX("Ground fog drift direction")},
        {"env.groundFogSoftness", TX("Ground fog softness")}, {"env.groundFogWisps", TX("Ground fog wisps")},
        {"env.groundFogWispSize", TX("Ground fog wisp size")}, {"env.groundFogStreak", TX("Ground fog streak")},
        {"env.groundFogBillowSize", TX("Ground fog billow size")}, {"env.groundFogChurn", TX("Ground fog churn")},
        {"env.groundFogSun", TX("Ground fog sun")}, {"env.groundFogShade", TX("Ground fog shade brightness")},
        {"env.groundFogPushSize", TX("Ground fog push size")}, {"env.groundFogShadows", TX("Ground fog shadows")},
        {"env.groundFogColor", TX("Ground fog colour")}, {"env.groundFogShadeColor", TX("Ground fog shade colour")},
        // CONFIG > ENVIRONMENT > WEATHER
        {"env.weather.type", TX("Weather type")}, {"env.weather.count", TX("Intensity")}, {"env.weather.speed", TX("Fall speed")},
        {"env.weather.size", TX("Particle size")}, {"env.weather.color", TX("Particle colour")},
        {"env.weather.windSpeed", TX("Wind speed")}, {"env.weather.windDirection", TX("Wind direction")},
        {"env.gusts", TX("Gusts")}, {"env.foliageWind", TX("Foliage wind")},
        {"env.gustDensity", TX("Drift density")}, {"env.gustHeight", TX("Drift height")}, {"env.gustWisps", TX("Drift wisps")},
        {"env.gustFloor", TX("Floor powder")}, {"env.turbulence", TX("Turbulence")},
        {"env.particleOpacity", TX("Particle opacity")}, {"env.softness", TX("Soft intersections")},
        {"env.streak", TX("Rain streak length")}, {"env.particleLight", TX("Light response")},
        // CONFIG > ENVIRONMENT > WEATHER > Ground
        {"env.snow", TX("Snow coverage")}, {"env.wet", TX("Wetness")}, {"env.puddles", TX("Puddle coverage")},
        {"env.puddleHeight", TX("Puddle height")}, {"env.puddleDepth", TX("Puddle tolerance")},
        {"env.surfaceRadius", TX("Surface radius")}, {"env.surfaceX", TX("Surface centre X")}, {"env.surfaceY", TX("Surface centre Y")},
        {"env.maskScale", TX("Patch scale")}, {"env.ripple", TX("Ripples")}, {"env.reflectionRoughness", TX("Reflection roughness")},
        {"env.snowDepth", TX("Snow depth")},
        {"env.sand", TX("Sand coverage")}, {"env.sandDepth", TX("Sand depth")}, {"env.sandHarmonize", TX("Color harmonize")}, {"env.sandColor", TX("Sand colour")}, {"env.tumbleweeds", TX("Tumbleweeds")},
        // CONFIG > ENVIRONMENT > WEATHER > Lightning
        {"env.storm", TX("Lightning")}, {"env.stormStrength", TX("Lightning intensity")},
        {"env.stormInterval", TX("Strike interval")}, {"env.stormRadius", TX("Strike radius")},
        // CONFIG > CAMERA > DEPTH OF FIELD and LENS FLARE (Lens/LensFxMath.h)
        {"lens.dof.focus", TX("Focus distance")}, {"lens.dof.fstop", TX("Aperture")}, {"lens.dof.focalLength", TX("Focal length")},
        {"lens.dof.foreground", TX("Foreground blur")}, {"lens.dof.range", TX("Sharp band")},
        {"lens.dof.nearStart", TX("Near: fully blurred")}, {"lens.dof.nearEnd", TX("Near: sharp from")},
        {"lens.dof.farStart", TX("Far: sharp until")}, {"lens.dof.farEnd", TX("Far: fully blurred")},
        {"lens.dof.maxBlur", TX("Largest blur")}, {"lens.dof.gamma", TX("Bokeh gamma")}, {"lens.dof.roundness", TX("Blade curve")},
        {"lens.dof.rotation", TX("Bokeh rotation")}, {"lens.dof.squeeze", TX("Anamorphic squeeze")}, {"lens.dof.edge", TX("Bokeh rim")},
        {"lens.flare.intensity", TX("Flare intensity")}, {"lens.flare.threshold", TX("Flare source threshold")},
        {"lens.flare.halo", TX("Flare halo")}, {"lens.flare.streak", TX("Flare streak")}, {"lens.flare.streakLen", TX("Flare streak length")},
        {"lens.flare.star", TX("Flare spikes")}, {"lens.flare.glow", TX("Flare glow")}, {"lens.flare.sun", TX("Sun flare")},
        {"lens.flare.dirt", TX("Lens dirt")},
        // CONFIG > CAMERA > LENS RAIN
        {"lens.rain.amount", TX("Lens rain amount")}, {"lens.rain.size", TX("Drop size")}, {"lens.rain.slide", TX("Drop slide")},
        {"lens.rain.trails", TX("Drop trails")}, {"lens.rain.impact", TX("Drop impact")},
        {"lens.rain.refraction", TX("Drop refraction")}, {"lens.rain.blur", TX("Drop softness")},
        {"lens.rain.visibility", TX("Lens rain visibility")},
    };
    return names;
}
std::string Name(const std::string& id) { const auto n = Names().find(id); return n == Names().end() ? id : n->second; }
bool Has(const std::string& list, const std::string& id) { return (" " + list + " ").find(" " + id + " ") != std::string::npos; }
// The procedural environment follows CONFIG's ENVIRONMENT cards, in their order, and each card's
// keys are listed in the order CONFIG's pages show them (values with no CONFIG control last).
struct EnvGroup { const char* id; const char* title; const char* keys; };
const EnvGroup kEnvGroups[] = {
    {"looks", TX("Looks"), "exposure saturation contrast tint bloom bloomThreshold vignette grain chromatic"},
    {"sky", TX("Sky"), "sky timeOfDay sunPath sunHeight sunAzimuth sunElevation sunPower haze stars sunColor moon moonPhase moonSize moonColor clouds hideMapClouds coverage density cloudBase cloudDepth cloudScale windSpeed cloudRain"},
    // CONFIG's Light, Shadows and Exposure groups, then the values with no control.
    {"lighting", TX("Lighting"), "enabled mapLightPower ambient playerFill bounce sunAngle lampAngle shadowSoftness exposureBias sunRelight bakedFill"},
    {"fog", TX("Fog"), "alyxFog fogDensity fogStart fogRange fogHeight fogNoise fogColor lightShafts fogLightIntensity scatter groundFog groundFogCoverage groundFogHeight groundFogSoftness groundFogWisps groundFogWispSize groundFogStreak groundFogDetail groundFogBillowSize groundFogColor groundFogSun groundFogShade groundFogShadows groundFogShadeColor groundFogFlow groundFogPushSize groundFogRecovery groundFogSwirl groundFogWind groundFogWindAngle groundFogChurn fogBase localFogRadius fogX fogY fogZ"},
    {"weather", TX("Weather"), "weather.type weather.count weather.speed weather.windSpeed weather.windDirection gusts foliageWind gustDensity gustHeight gustWisps gustFloor weather.size weather.color turbulence particleOpacity softness streak particleLight"},
    {"ground", TX("Ground"), "wet puddles snow snowDepth sand sandDepth sandHarmonize sandColor tumbleweeds puddleHeight puddleDepth surfaceRadius surfaceX surfaceY maskScale ripple reflectionRoughness"},
    {"lightning", TX("Lightning"), "storm stormStrength stormInterval stormRadius"},
};
// Position of `word` in a space-separated list, or -1.
int IndexIn(const std::string& list, const std::string& word) {
    size_t at = 0; int i = 0;
    while (at < list.size()) {
        size_t end = list.find(' ', at); if (end == std::string::npos) end = list.size();
        if (list.compare(at, end - at, word) == 0) return i;
        at = end + 1; ++i;
    }
    return -1;
}
const EnvGroup& EnvGroupOf(const std::string& key) {
    for (const auto& g : kEnvGroups) if (IndexIn(g.keys, key) >= 0) return g;
    return kEnvGroups[2];
}
// The lens values a key can move: the continuous ones. The on/off switches, the mode, autofocus,
// blade and ghost counts, the iris shape, the tint palettes, quality and debug stay CONFIG settings.
const char* const kLensKeys[] = {"dof.focus", "dof.fstop", "dof.focalLength", "dof.foreground", "dof.range", "dof.nearStart",
    "dof.nearEnd", "dof.farStart", "dof.farEnd", "dof.maxBlur", "dof.gamma", "dof.roundness", "dof.rotation", "dof.squeeze",
    "dof.edge", "flare.intensity", "flare.threshold", "flare.halo", "flare.streak", "flare.streakLen", "flare.star",
    "flare.glow", "flare.sun", "flare.dirt",
    "rain.amount", "rain.size", "rain.slide", "rain.trails", "rain.impact", "rain.refraction", "rain.blur", "rain.visibility"};
// Sort key: CONFIG tab, then card, then the control's place on the card. Effects keep schema
// order within a card except the Skybox picker, which is WEATHER & SKY's first page.
int Rank(const ChannelSpec& s) {
    static const char* effects[] = {"lighting", "sky", "atmosphere"};
    // CONFIG's CAMERA tab comes first, its lens cards in the order of kLensKeys.
    if (s.family == "camera") {
        for (int i = 0; i < int(std::size(kLensKeys)); ++i) if (s.source == std::string("lens.") + kLensKeys[i]) return -1000 + i;
        return -1;
    }
    if (s.family == "effects") {
        for (int i = 0; i < 3; ++i) if (s.groupId == effects[i]) return i * 1000 + (s.id == "sky" ? 0 : 1);
        return 3000;
    }
    const std::string key = s.id.substr(4); // drop "env."
    for (int i = 0; i < int(std::size(kEnvGroups)); ++i)
        if (s.groupId == kEnvGroups[i].id) { const int at = IndexIn(kEnvGroups[i].keys, key); return 10000 + i * 1000 + (at < 0 ? 999 : at); }
    return 99999;
}
}
const std::vector<ChannelSpec>& Catalog() {
    static const auto catalog = [] {
        std::vector<ChannelSpec> out;
        auto add = [&](std::string id, std::string family, std::string group, std::string groupId,
                       std::string source, ChannelType type, double lo, double hi, int count, int offset, Value initial) {
            const std::string label = Name(id);
            out.push_back({id, label, family, group, groupId, source, type, lo, hi, count, offset, initial});
        };
        auto addEnv = [&](const std::string& key, ChannelType type, double lo, double hi, int count, Value initial) {
            const auto& g = EnvGroupOf(key);
            add("env." + key, "environment", g.title, g.id, "env." + key, type, lo, hi, count, 0, initial);
        };
        // WorldFields remains the owner of ranges/defaults. Exclude topology, quality,
        // shadow rebuild/takeover controls and particle-pack modes explicitly.
        for (const auto& f : Environment::WorldFields()) {
            const std::string id = f.name, page = f.page;
            if (!Has("exposure lightColor lightAmount lightUniform lightDirection sunPositionOverride sunPosition sunSize sunBrightness sunGlow sunGlowSize sunVisible skyDirection skyMirror skyTargets skyTint skyColor cloudTint cloudColor cloudsVisible cloudDensity cloudBrightness cloudSize cloudDrift worldTint worldColors worldStrength smokeTint smokeColors", id)) continue;
            // CONFIG's card titles (UI audit C1/C13): the first two now sit on LOOK beside the
            // Environment's LIGHTING, so they are named for what they hold.
            const std::string group = page == "lighting" ? TX("Sun & exposure") : page == "sky" ? TX("Skybox & clouds") : TX("Smoke & Tint");
            const bool colors = Has("lightColor skyColor cloudColor worldColors smokeColors", id);
            const int size = colors ? (id == "skyColor" ? 4 : 3) : 1;
            for (int off = 0; off < int(f.defaults.size()); off += size) {
                std::string key = id;
                ChannelType type = colors ? ChannelType::Colour : f.integer ? (f.max == 1 ? ChannelType::Bool : ChannelType::Enum) : ChannelType::Float;
                if (Has("lightDirection sunPosition skyDirection", id)) {
                    key += off == 0 ? ".yaw" : ".pitch";
                    type = off == 0 ? ChannelType::Angle : ChannelType::Float;
                } else if (int(f.defaults.size()) > size) {
                    const char* category[] = {"world", "props", "sunclouds", "effects"};
                    const std::string suffix = id == "worldColors" || id == "worldTint" ? category[off / size]
                        : id == "smokeColors" || id == "smokeTint" ? (off / size == 0 ? "T" : "CT")
                        : off == 0 ? "sky" : "fog";
                    key += "." + suffix;
                }
                Value initial; initial.numbers.assign(f.defaults.begin() + off, f.defaults.begin() + off + size);
                double lo = f.min;
                // CONFIG's exposure range starts at -1 = "auto". That is a mode, not a brightness: a key
                // holding it made the curve between keys run through negative exposures. A keyed exposure
                // is always a pinned value; keying while CONFIG is on auto records neutral 1.0 instead.
                if (id == "exposure") { lo = 0.02; initial.numbers.assign(1, 1.0); }
                add(key, "effects", group, page, id, type, lo, f.max, size, off, initial);
            }
        }
        add("sky", "effects", TX("Skybox & clouds"), "sky", "sky", ChannelType::SkyId, 0, 0, 0, 0, {});
        const std::string safe = "sky clouds coverage density cloudBase cloudDepth cloudScale windSpeed timeOfDay sunPath sunHeight sunAzimuth sunElevation sunPower haze stars fogDensity fogHeight fogBase fogNoise fogRange scatter lightShafts snow wet puddles puddleHeight puddleDepth surfaceRadius surfaceX surfaceY maskScale ripple ambient sunRelight turbulence particleOpacity softness streak particleLight bloom bloomThreshold saturation contrast vignette grain chromatic fogStart localFogRadius fogX fogY fogZ reflectionRoughness sunAngle bakedFill groundFog groundFogCoverage groundFogHeight groundFogDetail groundFogFlow groundFogRecovery groundFogSwirl groundFogWind groundFogWindAngle groundFogSoftness groundFogWisps groundFogWispSize groundFogStreak groundFogBillowSize groundFogChurn groundFogSun groundFogShade groundFogShadows groundFogPushSize"
            // Looks that change over a shot. The climate keys left out stay CONFIG settings: quality and
            // mode switches (contactShadows ao skyOcclusion autoExposure rainTexture particleDetail
            // bounceSteps), switches that rebuild or reserve something (relighting worldGi storm
            // sceneReflections), placements and seeds (bounce/storm centres, stormSeed, and
            // stormInterval, which re-times every strike), values derived from others (moonAzimuth and
            // moonElevation follow the time of day), retired slots (ssr gi relight puddleNative ...),
            // the RGB fields keyed as one colour below, and gusts, whose weather is still in progress.
            " cloudRain hideMapClouds moon moonPhase moonSize mapLightPower playerFill bounce lampAngle shadowSoftness exposureBias snowDepth stormStrength"
            // Wind you can see and the lightning: the renderer samples them every frame. The strike
            // interval re-times the strikes, so a keyed interval moves which strike is lit; it is
            // still the same strike at the same demo time, as a capture needs.
            " gusts gustDensity gustHeight gustWisps gustFloor sand sandDepth sandHarmonize tumbleweeds storm stormInterval stormRadius";
        for (const auto& f : Environment::ClimateSpecs()) {
            const std::string id = f.key;
            if (!Has(safe, id)) continue;
            const auto type = Has("sunAzimuth sunPath groundFogWindAngle", id) ? ChannelType::Angle : Has("sky clouds lightShafts hideMapClouds storm", id) ? ChannelType::Bool : ChannelType::Float;
            addEnv(id, type, f.lo, f.hi, 1, {{f.initial}, {}});
        }
        addEnv("enabled", ChannelType::Bool, 0, 1, 1, {{0}, {}});
        addEnv("exposure", ChannelType::Float, .05, 4, 1, {{1}, {}});
        addEnv("fogColor", ChannelType::Colour, 0, 255, 3, {{115,128,153}, {}});
        addEnv("tint", ChannelType::Colour, 0, 255, 3, {{255,255,255}, {}});
        addEnv("weather.color", ChannelType::Colour, 0, 255, 3, {{166,191,230}, {}});
        // Sun, moon and ground-fog colours: one colour each, as CONFIG's colour bar (EnvironmentClimateMath.h).
        for (const auto& k : Environment::ClimateColours()) {
            Value initial;
            for (int c = 0; c < 3; ++c) initial.numbers.push_back(Environment::ClimateColourToKey(k, Environment::ClimateSpecs()[k.red + c].initial));
            addEnv(k.id, ChannelType::Colour, 0, 255, 3, initial);
        }
        // Count/seed/extent/follow/topology stay in CONFIG. These values are sampled
        // by the deterministic precipitation shader at the capture's demo time.
        struct WeatherSpec { const char* id; double value, lo, hi; };
        // Intensity is CONFIG's percent (the particle count / 60): the count only fills a grid of
        // particles built once, so changing it never rebuilds anything. Wind is CONFIG's speed and
        // compass direction; EnvironmentScene.cpp turns them into the x/y the weather stores.
        for (auto w : {WeatherSpec{"type",0,0,7}, {"count",30,0,100}, {"speed",600,0,1500}, {"size",1,.1,12}, {"windSpeed",40,0,500}})
            addEnv(std::string("weather.") + w.id, std::string(w.id) == "type" ? ChannelType::Enum : ChannelType::Float,
                w.lo, w.hi, 1, {{w.value}, {}});
        addEnv("weather.windDirection", ChannelType::Angle, 0, 360, 1, {{0}, {}});
        // Foliage wind (Props/Props.cpp `props wind`): CONFIG shows it on the Weather card.
        add("env.foliageWind", "environment", TX("Weather"), "weather", "props.wind", ChannelType::Float, 0, 200, 1, 0, {{0}, {}});
        // CONFIG > CAMERA: the lens (Lens/LensFxMath.h owns ranges and defaults).
        for (const char* key : kLensKeys)
            for (int p = 0; p < Lens::ParamCount; ++p) {
                const auto& spec = Lens::Specs()[p];
                if (std::string(spec.key) != key) continue;
                const bool dof = std::string(key).rfind("dof.", 0) == 0;
                const bool rain = std::string(key).rfind("rain.", 0) == 0;
                add(std::string("lens.") + key, "camera", dof ? TX("Depth of field") : rain ? TX("Lens rain") : TX("Lens flare"),
                    dof ? "dof" : rain ? "rain" : "flare",
                    std::string("lens.") + key, std::string(key) == "dof.rotation" ? ChannelType::Angle : ChannelType::Float,
                    spec.min, spec.max, 1, 0, {{double(spec.def)}, {}});
                out.back().lensParamIndex = p;
                break;
            }
        // Keep the inspector in CONFIG's tab/card order, regardless of schema order.
        std::stable_sort(out.begin(), out.end(), [](const ChannelSpec& a, const ChannelSpec& b) { return Rank(a) < Rank(b); });
        return out;
    }();
    return catalog;
}
const ChannelSpec* FindCatalogSpec(const std::string& id) {
    if (id.rfind("obj.", 0) == 0) return ObjectSpecById(id);
    static const auto index = [] {
        std::unordered_map<std::string, const ChannelSpec*> m;
        const auto& cat = Catalog();
        m.reserve(cat.size() * 2);
        for (const auto& s : cat) m.emplace(s.id, &s);
        return m;
    }();
    auto it = index.find(id);
    return it != index.end() ? it->second : ObjectSpecById(id);
}
}
