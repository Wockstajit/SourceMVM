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

// The keys that mean "this pass is doing something", with the value that means it is not (PASS_NEUTRAL).
struct Neutral { const char* key; float off; };
const Neutral kPassNeutral[] = {
	{ "storm", 0 },
	{ "fogDensity", 0 },{ "groundFog", 0 },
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
	const float wt = (just && just->Has("weatherType", v)) ? v : (float)m.weather.type;
	if (wt != 0.0f) return true;
	if (m.objectsEnabled > 0) return true;
	const float exposure = (just && just->Has("exposure", v)) ? v : m.exposure;
	if (std::fabs(exposure - 1.0f) > 1e-4f) return true;
	static const char* const tk[3] = { "tintR", "tintG", "tintB" };
	for (int i = 0; i < 3; ++i) {
		const float t = (just && just->Has(tk[i], v)) ? v : m.tint[i];
		if (std::fabs(t - 1.0f) > 1e-4f) return true;
	}
	return false;
}

void EnsureEnabled(PanelCtx& c) {
	Local().envBypassed = false;
	if (!c.m.look.On(K::Enabled)) Env(c, "climate enabled 1");
	else if (!c.m.look.sceneOn) Env(c, "on");
}

void ReleaseIfIdle(PanelCtx& c, const Just* just) {
	if (!AnyPassOn(c.m.look, just)) {
		Env(c, "climate enabled 0");
		Env(c, "off");
	}
}

// ---------------------------------------------------------------------------------------------- rows

bool ValueRow(Column& col, const char* id, const Def& d, float cur, float& out, bool enabled,
	bool hasDefault, float defaultValue) {
	float v = std::clamp(cur, d.min, d.max);
	SliderSpec spec;
	spec.min = d.min;
	spec.max = d.max;
	spec.step = CfgCam::StepOf(d.decimals);
	spec.fillFromZero = d.min < 0.0f && d.max > 0.0f;
	spec.hasDefault = hasDefault;
	spec.defaultValue = std::clamp(defaultValue, std::min(d.min, d.max), std::max(d.min, d.max));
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
	const float defVal = DefaultOf(LookModel::KeyName(key));
	float v = 0.0f;
	ImGui::PushID(key);
	const bool changed = ValueRow(col, "cs", d, c.m.look.v[key], v, enabled, true, defVal);
	ImGui::PopID();
	if (!changed) return false;
	EnsureEnabled(c);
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

namespace {

ImU32 ColourOf(const float rgb01[3]) {
	auto ch = [](float v) { return (uint32_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
	return Rgb((ch(rgb01[0]) << 16) | (ch(rgb01[1]) << 8) | ch(rgb01[2]));
}

// The colour row: a compact bounded swatch chip (eliminates pure-white full-width halation),
// tabular hex readout and chevron inside a clean clickable field. Returns true when pressed.
bool ColourBar(Column& col, const char* id, const char* label, ImU32 colour, const char* hex, bool open, const char* tip) {
	const Rect row = col.Row();
	const float lw = CfgCam::LabelWidth(label);
	CfgCam::RowCaption(row, label, true);
	const Surface& s = Surf();
	const float fh = std::min(row.H(), S(Metric::SegH));
	const Rect field(row.min.x + lw + S(4.0f), row.Center().y - fh * 0.5f, row.max.x, row.Center().y + fh * 0.5f);
	const ImGuiID iid = ImGui::GetID(id);
	ImGui::ItemAdd(ImRect(field.min, field.max), iid);
	bool hovered = false, held = false;
	const bool pressed = ImGui::ButtonBehavior(ImRect(field.min, field.max), iid, &hovered, &held);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float rad = S(s.controlRadius);
	dl->AddRectFilled(field.min, field.max, hovered ? s.controlHover : s.field, rad);
	dl->AddRect(field.min, field.max, open ? AccentLine(Acc()) : (hovered ? s.controlLine : s.fieldLine), rad, 0, 1.0f);
	ImGuiContext* g = ImGui::GetCurrentContext();
	if (g && g->NavCursorVisible && g->NavId == iid)
		FocusRing(dl, field, rad);
	// Compact swatch chip (36x16 @ 1080p) inset concentrically inside the field.
	const float pad = S(4.0f);
	const float chipW = std::min(S(36.0f), std::max(S(18.0f), field.W() * 0.28f));
	const Rect chip(field.min.x + pad, field.min.y + pad, field.min.x + pad + chipW, field.max.y - pad);
	const float chipRad = InnerRadius(rad, pad * 0.5f, S(2.0f));
	dl->AddRectFilled(chip.min, chip.max, colour, chipRad);
	dl->AddRect(chip.min, chip.max, s.controlLine, chipRad, 0, 1.0f);
	const float chevW = S(22.0f);
	TabularTextIn(dl, FontRole::Num, Rect(chip.max.x + S(8.0f), field.min.y, field.max.x - chevW, field.max.y),
		open ? Ink::Strong : Ink::Body, hex, 0.0f);
	DrawIcon(dl, open ? Icon::ChevronDown : Icon::ChevronRight, ImVec2(field.max.x - chevW * 0.5f, field.Center().y),
		S(11.0f), open ? Acc().base : Ink::Muted, kIconStrokeRegular);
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
	if (n <= 0) return -1;
	const float lw = (label && *label) ? CfgCam::LabelWidth(label) : 0.0f;
	const float gap = S(6.0f);
	const float colAvail = col.Right() - col.Left() - lw;
	float need = gap * (float)(n - 1);
	for (int i = 0; i < n; ++i) need += ButtonWidth(labels[i]);
	int pressed = -1;
	ImGui::PushID(id);
	if (n > 1 && need > colAvail) {
		// Fit beats alignment: wrap buttons cleanly onto lines when narrow or translated.
		for (int from = 0; from < n;) {
			const Rect row = col.Row(Surf().controlH);
			if (from == 0 && label && *label) CfgCam::RowCaption(row, label, true);
			const float startX = row.min.x + lw;
			const float lineAvail = row.max.x - startX;
			int to = from + 1;
			float lineNeed = ButtonWidth(labels[from]);
			while (to < n) {
				const float nw = ButtonWidth(labels[to]);
				if (lineNeed + gap + nw > lineAvail) break;
				lineNeed += gap + nw;
				++to;
			}
			const int count = to - from;
			const float avail = lineAvail - gap * (float)(count - 1);
			float sumW = 0.0f;
			for (int i = from; i < to; ++i) sumW += ButtonWidth(labels[i]);
			float x = startX;
			for (int i = from; i < to; ++i) {
				const float bw = ButtonWidth(labels[i]);
				const float w = count == 1 ? lineAvail : (sumW > 0.0f ? std::min(lineAvail, std::max(bw, avail * bw / sumW)) : avail / (float)count);
				ImGui::PushID(i);
				if (Button("b", Rect(x, row.min.y, std::min(row.max.x, x + w), row.max.y), labels[i],
					(on && on[i]) ? ButtonKind::Toggled : ButtonKind::Plain, !enabled || enabled[i]))
					pressed = i;
				if (tips && tips[i] && *tips[i]) Tooltip(tips[i]);
				ImGui::PopID();
				x += w + gap;
			}
			from = to;
		}
		ImGui::PopID();
		return pressed;
	}
	const Rect row = col.Row(Surf().controlH);
	if (label && *label) CfgCam::RowCaption(row, label, true);
	const float avail = row.max.x - (row.min.x + lw) - gap * (float)(n - 1);
	float sumW = 0.0f;
	for (int i = 0; i < n; ++i) sumW += ButtonWidth(labels[i]);
	float x = row.min.x + lw;
	for (int i = 0; i < n; ++i) {
		const float bw = ButtonWidth(labels[i]);
		const float w = sumW > 0.0f ? std::max(bw, avail * bw / sumW) : avail / (float)n;
		ImGui::PushID(i);
		if (Button("b", Rect(x, row.min.y, std::min(row.max.x, x + w), row.max.y), labels[i],
			(on && on[i]) ? ButtonKind::Toggled : ButtonKind::Plain, !enabled || enabled[i]))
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

// The defaults, then the off writes again, so the passes end off whatever a default wrote.
template <size_t N> void ResetDefaults(PanelCtx& c, const char* const (&keys)[N]) {
	for (const char* k : keys) Env(c, "climate %s %s", k, NumG(DefaultOf(k)));
	ResetOff(c, keys);
}

// envPassResetters: a reset that covers one of a pass switch's keys drops that switch's memo.
template <size_t N> void DropMemos(const char* const (&keys)[N]) {
	Session& s = Local();
	if (Contains(keys, "fogDensity") || Contains(keys, "lightShafts")) s.fogMemo = false;
	if (Contains(keys, "bloom") || Contains(keys, "saturation") || Contains(keys, "contrast")) s.colorMemo = false;
}

// envAfterReset: never enables the renderer; counts the pending writes before deciding whether the
// last pass is off.
template <size_t N> void AfterReset(PanelCtx& c, const char* const (&keys)[N], const Just* extra) {
	DropMemos(keys);
	Just just;
	for (const char* k : keys) just.Set(k, DefaultOf(k));
	if (extra)
		for (const auto& kv : extra->keys) just.Set(kv.first.c_str(), kv.second);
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

void ResetRayTracing(PanelCtx& c) {
	// Resets ONLY Ray Tracing engine/features/sky/sun/light/exposure/tone (+ native CS2 sky/sun
	// controls consolidated into Ray Tracing). Never touches Weather or Fog.
	c.act.Run("mirv_rt engine off");
	c.act.Run("mirv_rt preset balanced");
	c.act.Run("mirv_rt denoiser auto");
	c.act.Run("mirv_rt denoiser_quality dlaa");
	c.act.Run("mirv_rt sharpness 0.2");
	c.act.Run("mirv_rt denoiser_detail 0.55");
	c.act.Run("mirv_rt gi_spp auto");
	c.act.Run("mirv_rt path all 0");
	c.act.Run("mirv_rt hdri storm");
	c.act.Run("mirv_rt sky_rot 0");
	c.act.Run("mirv_rt sky_tilt 0");
	c.act.Run("mirv_rt sky_mirror 0");
	c.act.Run("mirv_rt sky_clouds 0.52");
	c.act.Run("mirv_rt sky_storm 0.15");
	c.act.Run("mirv_rt sky_density 1");
	c.act.Run("mirv_rt sky_height 1500");
	c.act.Run("mirv_rt sky_wind 8");
	c.act.Run("mirv_rt sky_wind_dir 30");
	c.act.Run("mirv_rt sky_wisps 0.4");
	c.act.Run("mirv_rt sky_contrails 0.3");
	c.act.Run("mirv_rt sky_haze 0.5");
	c.act.Run("mirv_rt moon 1");
	c.act.Run("mirv_rt moon_phase 0.5");
	c.act.Run("mirv_rt moon_size 1.6");
	c.act.Run("mirv_rt stars 0.6");
	c.act.Run("mirv_rt sun_power 1");
	c.act.Run("mirv_rt sun_angle 1.15");
	c.act.Run("mirv_rt sun_color 1 1 1");
	c.act.Run("mirv_rt map_lights 1");
	c.act.Run("mirv_rt fill_lights 1");
	c.act.Run("mirv_rt gi_bounce 1");
	c.act.Run("mirv_rt gi_sky 1");
	c.act.Run("mirv_rt player_fill 1");
	c.act.Run("mirv_rt shadow_softness 1");
	c.act.Run("mirv_rt lamp_angle 1");
	c.act.Run("mirv_rt tonemap agx_punchy");
	c.act.Run("mirv_rt exposure auto");
	c.act.Run("mirv_rt exposure_bias 0");
	c.act.Run("mirv_rt progressive off");
	c.act.Run("mirv_rt offline_spp 32");
	c.act.Run("mirv_rt shutter_subframes 1");
	c.act.Run("mirv_rt shutter_angle 180");
	c.act.Run("mirv_rt shutter_kernel tent");
	c.act.Run("mirv_rt sun auto"); // last: the edits above would otherwise pin the sun off the map's
	ResetSunExposure(c);
	ResetSkyboxClouds(c);
	Session& s = Local();
	s.lastRtEngine = "full";
	s.sunCustomOpen = false;
	s.skyTintActive = 0;
	s.skyTintBrightness = 255.0f;
	s.skyCustomOpen = false;
	s.cloudCustomOpen = false;
	s.cloudsHidden = false;
	s.cloudDensityBeforeHide = 1.0f;
	s.skyPendingDelete.clear();
}

void ResetFog(PanelCtx& c) {
	ResetOff(c, kFogKeysReset);
	ResetDefaults(c, kFogKeysReset);
	static const char* const scene[] = { "fogR", "fogG", "fogB" };
	SceneDefaults(c, scene, 3);
	c.act.Run("mirv_rt fog 0");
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
	c.act.Run("mirv_rt wetness 0");
	c.act.Run("mirv_rt puddles 0");
	c.act.Run("mirv_rt rain 0");
	c.act.Run("mirv_rt debris 0");
	c.act.Run("mirv_rt rain_engine engine");
	ResetDefaults(c, kWeatherKeysReset);
	Just extra;
	extra.Set("weatherType", 0.0f);
	AfterReset(c, kWeatherKeysReset, &extra);
	Local().weatherMemo = false;
	Local().weatherArmed = false;
}

void ResetSunExposure(PanelCtx& c) {
	c.act.Run("mirv_filmmaker world exposure auto quiet");
	c.act.Run("mirv_filmmaker world exposure adapt off quiet");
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
	// `reset environment`, not `reset all`: this tab only. Also resets Ray Tracing (engine, sky,
	// sun, light, weather/fog mirrors), CS2 native sun/exposure/skybox/clouds, Event FX and Map.
	ResetRayTracing(c);
	c.act.Run("mirv_rt wetness 0");
	c.act.Run("mirv_rt puddles 0");
	c.act.Run("mirv_rt rain 0");
	c.act.Run("mirv_rt fog 0");
	c.act.Run("mirv_rt debris 0");
	c.act.Run("mirv_rt rain_engine engine");
	c.act.Run("mirv_filmmaker environment reset environment");
	c.act.Run("mirv_relight lighteditor off");
	c.act.Run("mirv_relight lights reset");
	c.act.Run("mirv_filmmaker props clear");
	c.act.Run("mirv_filmmaker props wind 0");
	c.act.Run("mirv_filmmaker effects reset look");
	c.act.Run("mirv_filmmaker eventfx reset");
	c.act.Run("mirv_filmmaker altenv reset");
	// The local half: what never mirrors back from C++.
	Session& s = Local();
	s.presetName[0] = 0;
	s.presetNameSeeded = false;
	s.presetFilter[0] = 0;
	s.deleteArmed.clear();
	s.weatherMemo = false;
	s.weatherArmed = false;
	s.fogMemo = false;
	s.colorMemo = false;
	s.envBypassed = false;
	s.resetArmed = false;
	s.fxResetArmed = false;
	s.eventFxDeleteArmed = 0;
}

// ---------------------------------------------------------------------------------------------- the pass switches

namespace {

struct PassKey { int key; float off, restore; bool counts; };
// keys: [[climateKey, offValue, restoreValue], ...]; counts: whether the key being non-neutral means the
// card is on.
const PassKey kFogPass[2] = { { K::FogDensity, 0, 0.05f, true }, { K::LightShafts, 0, 1, false } };

void PassKeys(Pass, const PassKey*& keys, int& n, bool*& memo, float*& vals) {
	Session& s = Local();
	keys = kFogPass; n = 2; memo = &s.fogMemo; vals = s.fogVals;
}

void PassTurnOn(PanelCtx& c, Pass p) {
	const M& m = c.m.look;
	const PassKey* keys; int n; bool* memo; float* vals;
	PassKeys(p, keys, n, memo, vals);
	EnsureEnabled(c);
	float v[2];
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
	if (p == Pass::Fog && m.rt.Active() && m.rt.fog > 1e-4f) return true;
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
		if (p == Pass::Fog) c.act.Run("mirv_rt fog 0");
		ReleaseIfIdle(c, &justOff);
		return;
	}
	PassTurnOn(c, p);
}

// ---------------------------------------------------------------------------------------------- Color & lens A/B + Global Environment A/B

namespace {

const int kColorKeys[6] = { K::Bloom, K::Vignette, K::Grain, K::Chromatic, K::Saturation, K::Contrast };
const float kColorNeutrals[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f };

} // namespace

bool ColorOn(const M& m) {
	if (std::fabs(m.exposure - 1.0f) > 1e-4f) return true;
	for (int i = 0; i < 3; ++i)
		if (std::fabs(m.tint[i] - 1.0f) > 1e-4f) return true;
	if (!m.On(K::Enabled)) return false;
	for (int i = 0; i < 6; ++i)
		if (std::fabs(m.v[kColorKeys[i]] - kColorNeutrals[i]) > 1e-4f) return true;
	return false;
}

bool ColorCanToggle(const M& m) {
	if (ColorOn(m)) return true;
	if (Local().colorMemo) return true;
	for (int i = 0; i < 6; ++i)
		if (m.hasHeld[kColorKeys[i]] && std::fabs(m.held[kColorKeys[i]] - kColorNeutrals[i]) > 1e-4f) return true;
	return false;
}

void ColorToggle(PanelCtx& c) {
	const M& m = c.m.look;
	Session& s = Local();
	if (ColorOn(m)) {
		s.colorMemo = true;
		for (int i = 0; i < 6; ++i) s.colorGradeVals[i] = m.v[kColorKeys[i]];
		s.colorExposure = m.exposure;
		for (int i = 0; i < 3; ++i) s.colorTint[i] = m.tint[i];
		Env(c, "pass-off bloom 0 vignette 0 grain 0 chromatic 0 saturation 1 contrast 1");
		Env(c, "set exposure 1");
		Env(c, "set tintR 1");
		Env(c, "set tintG 1");
		Env(c, "set tintB 1");
		Just j;
		for (int i = 0; i < 6; ++i) j.Set(LookModel::KeyName(kColorKeys[i]), kColorNeutrals[i]);
		j.Set("exposure", 1.0f); j.Set("tintR", 1.0f); j.Set("tintG", 1.0f); j.Set("tintB", 1.0f);
		ReleaseIfIdle(c, &j);
		return;
	}
	if (!ColorCanToggle(m)) return;
	bool needClimate = false;
	float restore[6];
	for (int i = 0; i < 6; ++i) {
		const int k = kColorKeys[i];
		restore[i] = s.colorMemo ? s.colorGradeVals[i] : (m.hasHeld[k] ? m.held[k] : kColorNeutrals[i]);
		if (std::fabs(restore[i] - kColorNeutrals[i]) > 1e-4f) needClimate = true;
	}
	if (needClimate) EnsureEnabled(c);
	for (int i = 0; i < 6; ++i)
		if (std::fabs(restore[i] - kColorNeutrals[i]) > 1e-4f)
			Env(c, "climate %s %s", LookModel::KeyName(kColorKeys[i]), NumG(restore[i]));
	if (s.colorMemo) {
		if (std::fabs(s.colorExposure - 1.0f) > 1e-4f) Env(c, "set exposure %s", NumQ(s.colorExposure, 2));
		if (std::fabs(s.colorTint[0] - 1.0f) > 1e-4f || std::fabs(s.colorTint[1] - 1.0f) > 1e-4f || std::fabs(s.colorTint[2] - 1.0f) > 1e-4f) {
			Env(c, "set tintR %s", NumQ(s.colorTint[0], 4));
			Env(c, "set tintG %s", NumQ(s.colorTint[1], 4));
			Env(c, "set tintB %s", NumQ(s.colorTint[2], 4));
		}
	}
}

bool EnvBypassCanToggle(const M& m) {
	return m.sceneOn || Local().envBypassed || AnyPassOn(m, nullptr);
}

void EnvBypassToggle(PanelCtx& c) {
	const M& m = c.m.look;
	Session& s = Local();
	if (m.sceneOn) {
		s.envBypassPrevClimate = m.On(K::Enabled);
		s.envBypassed = true;
		Env(c, "off");
		return;
	}
	// Restore losslessly: re-enable the Environment scene, restoring climate.enabled ONLY when
	// it was previously enabled so dormant climate passes are never woken unintentionally.
	s.envBypassed = false;
	Env(c, "on");
	if (s.envBypassPrevClimate) Env(c, "climate enabled 1");
}

bool AnyLookModified(const M& m) {
	if (m.rt.Active()) return true;
	if (m.sceneOn || AnyPassOn(m, nullptr) || Local().envBypassed) return true;
	if (m.objectCount > 0 || m.placedCount > 0) return true;
	if (m.eventFx.on || !m.eventFx.presets.empty()) return true;
	if (m.exposurePinned > 0.0f || m.exposureAdapt) return true;
	if (!m.skyCurrent.empty() || m.skyYaw != 0.0f || m.skyPitch != 0.0f || m.skyMirror || m.skyTinted || m.cloudTinted) return true;
	if (std::fabs(m.cloudDensity - 1.0f) > 1e-3f || std::fabs(m.cloudSize - 1.0f) > 1e-3f || std::fabs(m.cloudDrift - 1.0f) > 1e-3f || std::fabs(m.cloudBright - 1.0f) > 1e-3f) return true;
	if (m.sunYaw != 0.0f || m.sunPitch != 0.0f || !m.sunVisible || !m.engineLights || !m.bakedShadows || !m.dynamicShadows) return true;
	if (m.lightRgb[0] != 255 || m.lightRgb[1] != 255 || m.lightRgb[2] != 255) return true;
	if (m.foliageWind > 0.0f) return true;
	return false;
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
	if (m.rt.Active() && (m.rt.wetness > 1e-4f || m.rt.puddles > 1e-4f || m.rt.rain > 1e-4f || m.rt.debris > 1e-4f)) return true;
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
		c.act.Run("mirv_rt wetness 0");
		c.act.Run("mirv_rt puddles 0");
		c.act.Run("mirv_rt rain 0");
		c.act.Run("mirv_rt debris 0");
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
	if (!strcmp(word, "clear")) {
		c.act.Run("mirv_rt wetness 0");
		c.act.Run("mirv_rt puddles 0");
		c.act.Run("mirv_rt rain 0");
		c.act.Run("mirv_rt debris 0");
	}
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

std::string FogSummary(const M& m) {
	std::string s;
	const bool en = m.On(K::Enabled);
	auto add = [&](const char* part) { if (!s.empty()) s += kDot; s += part; };
	if (en && m.v[K::FogDensity] > 0.0f)
		add(m.On(K::AlyxFog) ? TF("Alyx {0}", Fmt("%.2f", (double)m.v[K::FogDensity])) : TF("Height {0}", Fmt("%.2f", (double)m.v[K::FogDensity])));
	else if (m.rt.Active() && m.rt.fog > 1e-4f)
		add(TF("Volumetric {0}", Fmt("%.2f", (double)m.rt.fog)));
	if (en && m.v[K::GroundFog] > 0.0f) add(TF("ground {0}", Fmt("%.2f", (double)m.v[K::GroundFog])));
	if (!s.empty() && en && m.On(K::LightShafts)) add(T("shafts"));
	return s.empty() ? std::string(T("Off")) : s;
}

std::string WeatherSummary(const M& m) {
	static const char* const shown[8] = { TX("Clear##weather"), TX("Rain"), TX("Snow"), TX("Ash"), TX("Embers"), TX("Motes"), TX("Smoke"), TX("Sand") };
	const bool en = m.On(K::Enabled);
	std::string s;
	auto add = [&](const std::string& part) { if (!s.empty()) s += kDot; s += part; };
	if (m.weather.type > 0 && m.weather.type < 8)
		add(std::string(Sandstorm(m) ? T("Sandstorm") : T(shown[m.weather.type])) + kDot + Fmt("%d%%", (int)std::lround(m.weather.count / 60.0f)));
	else if (m.rt.Active() && m.rt.rain > 1e-4f)
		add(std::string(T("Rain")) + kDot + Fmt("%d%%", (int)std::lround(m.rt.rain * 100.0f)));
	if ((en && (m.v[K::Wet] > 0.0f || m.v[K::Puddles] > 0.0f || m.v[K::Snow] > 0.0f || m.v[K::Sand] > 0.0f))
		|| (m.rt.Active() && (m.rt.wetness > 1e-4f || m.rt.puddles > 1e-4f)))
		add(T("ground response"));
	if (m.rt.Active() && m.rt.debris > 1e-4f) add(T("wind debris"));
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
