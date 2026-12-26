// Config › Look: the Environment's own cards (the added renderer): the scene preset, Looks, Sky,
// Lighting, Fog and Weather. Ported from Panorama/ConfigHudClimateJs.h, ConfigHudEnvironmentTabJs.h
// (precipitation) and ConfigHudEnvironmentStateJs.h (the scene preset menu): the same rows in the same
// order, the same ranges and the same console line behind each. The Panorama cards' pages (Fog and
// Ground fog; General, Rain, Snow, Sand and Storm) are groups here; picking a weather opens its group,
// as it turned the page.

#include "LookUi.h"

namespace Filmmaker {
namespace Ui {
namespace Look {

using K = LookModel::Key;

namespace {

// A scene value row (`environment set <key> <value>`): exposure. Never enables the renderer, as the
// Panorama envSceneSlider did not.
void SceneSlider(PanelCtx& c, Column& col, const char* id, const char* label, const char* key, float cur, float lo, float hi,
	const char* tip) {
	const Def d = { -1, label, lo, hi, 2, "", false, tip };
	float v = 0.0f;
	if (ValueRow(col, id, d, cur, v)) Env(c, "set %s %s", key, NumQ(v, 2));
}

// The colour rows' writes: three keys, each as the Panorama colorField wrote it (four decimals).
void WriteColour(PanelCtx& c, const char* verb, const char* const keys[3], const float rgb[3]) {
	for (int i = 0; i < 3; ++i) Env(c, "%s %s %s", verb, keys[i], NumQ(rgb[i], 4));
}

// The two ground fog starting points, key for key in the Panorama object's order.
struct Pair { const char* key; const char* value; };
const Pair kMistClimate[] = {
	{ "fogDensity", "0.02" }, { "fogStart", "0" }, { "fogHeight", "500" }, { "fogNoise", "0.5" }, { "lightShafts", "1" },
	{ "groundFog", "0.2" }, { "groundFogCoverage", "1" }, { "groundFogHeight", "70" }, { "groundFogDetail", "0.8" },
	{ "groundFogBillowSize", "500" }, { "groundFogSoftness", "0.7" }, { "groundFogWisps", "1" }, { "groundFogWispSize", "45" },
	{ "groundFogStreak", "0.8" }, { "groundFogChurn", "1.5" }, { "groundFogWind", "45" }, { "groundFogSun", "1" }, { "groundFogShade", "1.1" },
	{ "groundFogColorR", "0.98" }, { "groundFogColorG", "0.98" }, { "groundFogColorB", "0.97" },
	{ "groundFogShadeR", "0.95" }, { "groundFogShadeG", "0.97" }, { "groundFogShadeB", "1" },
};
const Pair kMistScene[] = { { "fogR", "0.86" }, { "fogG", "0.89" }, { "fogB", "0.93" } };
const Pair kSheetClimate[] = {
	{ "fogDensity", "0" }, { "lightShafts", "1" },
	{ "groundFog", "1" }, { "groundFogCoverage", "1" }, { "groundFogHeight", "56" }, { "groundFogDetail", "0.6" },
	{ "groundFogBillowSize", "220" }, { "groundFogSoftness", "0" }, { "groundFogWisps", "0.2" }, { "groundFogWispSize", "36" },
	{ "groundFogStreak", "0" }, { "groundFogChurn", "1" }, { "groundFogWind", "12" }, { "groundFogSun", "1" }, { "groundFogShade", "1" },
	{ "groundFogColorR", "0.93" }, { "groundFogColorG", "0.91" }, { "groundFogColorB", "0.87" },
	{ "groundFogShadeR", "1" }, { "groundFogShadeG", "1" }, { "groundFogShadeB", "1" },
};

template <size_t N> void ApplyPairs(PanelCtx& c, const char* verb, const Pair (&pairs)[N]) {
	for (const Pair& p : pairs) Env(c, "%s %s %s", verb, p.key, p.value);
}

} // namespace

// ---------------------------------------------------------------------------------------------- presets

// The saved scenes (everything the Look tab sets, scene objects included) and the starting looks. First
// in the list: a preset sets every card under it.
void PresetsCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
	if (Group(c, col, "config.look.presets.saved", T("Saved presets"), true, m.presets.empty() ? nullptr
		: TN((int)m.presets.size(), "{0} preset", "{0} presets"))) {
		// The field starts from the preset the scene was saved or loaded as (Panorama's envPresetOpen).
		if (!s.presetNameSeeded) {
			s.presetNameSeeded = true;
			if (!s.presetName[0] && !m.presetSaved.empty()) snprintf(s.presetName, sizeof(s.presetName), "%s", m.presetSaved.c_str());
		}
		auto save = [&]() { if (s.presetName[0]) Env(c, "save \"%s\"", s.presetName); };
		{
			const Rect row = col.Row();
			const float bw = ButtonWidth(T("Save"));
			const float gap = S(6.0f);
			if (CfgCam::NameField("presetname", Rect(row.min.x, row.min.y, row.max.x - bw - gap, row.max.y), s.presetName,
				(int)sizeof(s.presetName), T("Name this scene")))
				save();
			const float h = S(Surf().controlH);
			const float y = row.Center().y - h * 0.5f;
			if (Button("presetsave", Rect(row.max.x - bw, y, row.max.x, y + h), T("Save"), ButtonKind::Primary, s.presetName[0] != 0)) save();
			Tooltip(T("Saves the whole look under this name. A preset with the same name is replaced."));
		}
		Status(col, m.presetDirty ? T("Modified since last save") : "", Ink::Warn);
		if (m.presets.empty()) {
			NoteRow(col, T("No saved presets yet."));
		} else {
			// One row a preset: its name (the loaded one in the workspace colour), Load, and Delete, which
			// asks once on the row itself (Delete turns into Confirm) before the file goes.
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const float h = S(Surf().controlH), gap = S(6.0f);
			ImGui::PushID("presets");
			for (size_t i = 0; i < m.presets.size(); ++i) {
				const std::string& name = m.presets[i];
				const char* loadLabel = T("Load");
				const float lw = ButtonWidth(loadLabel);
				const float dw = h;
				// The name wraps (a long one makes its row taller; it is never cut).
				const float textW = col.Right() - col.Left() - lw - dw - gap * 2.0f - S(4.0f);
				const char* starts[4];
				const char* ends[4];
				const int nl = std::max(1, WrapLines(FontRole::BodyStrong, name.c_str(), textW, starts, ends, 4));
				const float lineH = TextSize(FontRole::BodyStrong, "Ag").y;
				const Rect row = col.Row(std::max(Metric::RowH, (nl * lineH + S(8.0f)) / Scale()));
				const float y = row.Center().y - h * 0.5f;
				const bool current = name == m.presetSaved;
				const ImU32 ink = current ? Tone::Environment : Ink::Body;
				float ty = row.Center().y - nl * lineH * 0.5f;
				for (int l = 0; l < nl; ++l, ty += lineH)
					Text(dl, FontRole::BodyStrong, ImVec2(row.min.x, ty), ink, starts[l], ends[l]);
				ImGui::PushID((int)i);
				float x = row.max.x;
				// The bin only asks: "Delete for good" sits down beside "Keep it", away from this spot.
				if (IconButton("delete", Rect(x - dw, y, x, y + h), Icon::Trash, ButtonKind::Quiet)) s.deleteArmed = name;
				Tooltip(T("Delete this preset"));
				x -= dw + gap;
				if (Button("load", Rect(x - lw, y, x, y + h), loadLabel, ButtonKind::Quiet)) {
					snprintf(s.presetName, sizeof(s.presetName), "%s", name.c_str());
					Env(c, "load \"%s\"", name.c_str());
					s.deleteArmed.clear();
				}
				ImGui::PopID();
			}
			ImGui::PopID();
			if (!s.deleteArmed.empty()) {
				NoteRow(col, TF("Delete {0}? The file is removed; the look on screen stays.", s.deleteArmed.c_str()), Ink::Warn);
				const Rect row = col.Row();
				const float bw = ButtonWidth(T("Keep it"));
				const float y = row.Center().y - h * 0.5f;
				const float dw = ButtonWidth(T("Delete for good"));
				const float keepX = row.max.x - bw;
				if (Button("deletegood", Rect(keepX - gap - dw, y, keepX - gap, y + h), T("Delete for good"), ButtonKind::Danger)) {
					Env(c, "delete \"%s\"", s.deleteArmed.c_str());
					s.deleteArmed.clear();
				}
				if (Button("keepit", Rect(keepX, y, row.max.x, y + h), T("Keep it"), ButtonKind::Plain)) s.deleteArmed.clear();
			}
		}
		const char* tools[2] = { T("Refresh list"), T("Reload map geometry") };
		const int hit = ButtonRow(col, "presettools", nullptr, tools, 2);
		if (hit == 0) Env(c, "rescan");
		else if (hit == 1) Env(c, "reload-geometry");
	}
	if (Group(c, col, "config.look.presets.looks", T("Starting looks"), true)) {
		static const char* const words[5] = { "storm", "winter", "sunset", "night", "sandstorm" };
		const char* names[5] = { T("Storm"), T("Winter"), T("Sunset"), T("Night"), T("Sandstorm") };
		const int pick = ActionPick(col, "looks", T("Start from"), names, 5);
		if (pick >= 0) Env(c, "look %s", words[pick]);
	}
}

// ---------------------------------------------------------------------------------------------- color & lens

void ColorCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	if (Group(c, col, "config.look.looks.color", T("Color"), true)) {
		SceneSlider(c, col, "exposure", TX("Exposure"), "exposure", m.exposure, 0.05f, 4.0f, nullptr);
		Clim(c, col, K::Saturation);
		Clim(c, col, K::Contrast);
		float rgb[3];
		if (Colour(col, "tint", TX("Scene tint"), m.tint, 1.0f, rgb)) {
			static const char* const keys[3] = { "tintR", "tintG", "tintB" };
			WriteColour(c, "set", keys, rgb);
		}
	}
	if (Group(c, col, "config.look.looks.lens", T("Lens"), true)) {
		Clim(c, col, K::Bloom);
		Clim(c, col, K::Vignette);
		Clim(c, col, K::Grain);
		Clim(c, col, K::Chromatic);
	}
}

// ---------------------------------------------------------------------------------------------- sky

void SkyCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	SkyWarn(c, col);
	if (Group(c, col, "config.look.sky.sun", T("Sun & sky"), true)) {
		Clim(c, col, K::TimeOfDay);
		Clim(c, col, K::SunPath);
		Clim(c, col, K::SunHeight);
		Clim(c, col, K::SunPower);
		Clim(c, col, K::Haze);
		Clim(c, col, K::Stars);
		const float cur[3] = { m.v[K::SunColorR], m.v[K::SunColorG], m.v[K::SunColorB] };
		float rgb[3];
		if (Colour(col, "suncolor", TX("Sun color"), cur, 2.0f, rgb,
			TX("Tints the sunlight, the sun disk and the sky glow. White keeps the natural color."))) {
			Env(c, "climate enabled 1");
			static const char* const keys[3] = { "sunColorR", "sunColorG", "sunColorB" };
			WriteColour(c, "climate", keys, rgb);
		}
	}
	if (Group(c, col, "config.look.sky.moon", T("Moon"), true)) {
		Clim(c, col, K::Moon);
		Clim(c, col, K::MoonPhase);
		Clim(c, col, K::MoonSize);
		const float cur[3] = { m.v[K::MoonColorR], m.v[K::MoonColorG], m.v[K::MoonColorB] };
		float rgb[3];
		if (Colour(col, "mooncolor", TX("Moon color"), cur, 2.0f, rgb,
			TX("Once the sun sets, the moon lights and shadows the map in this colour."))) {
			Env(c, "climate enabled 1");
			Env(c, "climate sky 1");
			static const char* const keys[3] = { "moonColorR", "moonColorG", "moonColorB" };
			WriteColour(c, "climate", keys, rgb);
		}
	}
	if (Group(c, col, "config.look.sky.clouds", T("Clouds"), true)) {
		ClimSwitch(c, col, "clouds", TX("Clouds"), K::Clouds, TX("Clouds can be used with either the map sky or the added sky."));
		ClimSwitch(c, col, "hidemap", TX("Hide map clouds"), K::HideMapClouds,
			TX("Keeps the map\xE2\x80\x99s own sky and hides only its own clouds. Turn Clouds on to put the cloud layer over it instead. With the added sky on, the map\xE2\x80\x99s clouds are always hidden."));
		Clim(c, col, K::Coverage);
		Clim(c, col, K::Density);
		Clim(c, col, K::CloudBase);
		Clim(c, col, K::WindSpeed);
		Clim(c, col, K::CloudRain);
	}
}

// ---------------------------------------------------------------------------------------------- lighting

void LightingCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	// What lights the scene, how its shadows look, and the Environment's own auto exposure.
	if (Group(c, col, "config.look.light.light", T("Light"), true)) {
		Clim(c, col, K::MapLightPower);
		Clim(c, col, K::Ambient);
		Clim(c, col, K::PlayerFill);
		LightSwitch(c, col, "fill", TX("Fill lights"), K::FillLights,
			TX("Map lights with no lamp of their own, there only to brighten a spot. Off removes them on every map."));
		Clim(c, col, K::Bounce);
		Clim(c, col, K::BounceSteps);
	}
	if (Group(c, col, "config.look.light.shadows", T("Shadows"), true)) {
		LightSwitch(c, col, "cast", TX("Cast shadows"), K::ContactShadows, TX("Sunlight and map lamps cast shadows from walls, props and players."));
		LightSwitch(c, col, "ao", TX("Ambient occlusion"), K::Ao, TX("Darkens corners, creases and contact points where less light can reach."));
		LightSwitch(c, col, "skyocc", TX("Sky occlusion"), K::SkyOcclusion, TX("Keeps sky light out of rooms, alleys and covered areas that cannot see the sky."));
		SubHead(col, T("Shadow sharpness"));
		Clim(c, col, K::SunAngle);
		Clim(c, col, K::LampAngle);
		Clim(c, col, K::ShadowSoftness);
		Status(col, m.occlusionReady ? "" : (m.occlusionStatus.empty() ? T("Map lighting data unavailable") : m.occlusionStatus.c_str()));
	}
	// Real HDR histogram auto exposure: drives Environment adaptation while relighting is on,
	// or drives standalone in-game adaptation directly when Sky / Lighting is off.
	if (Group(c, col, "config.look.light.exposure", T("Exposure"), true)) {
		const bool envLighting = m.sceneOn && m.On(K::Enabled) && m.On(K::Relighting);
		const bool autoOn = envLighting ? m.On(K::AutoExposure) : m.exposureAdapt;
		if (SwitchPress(col, "autoexp", TX("Auto exposure"), autoOn,
			TX("Measures the live HDR scene and smoothly adapts exposure, whether Sky / Lighting is on or off."))) {
			if (envLighting) {
				Env(c, "climate autoExposure %d", autoOn ? 0 : 1);
			} else {
				if (!autoOn) c.act.Run("mirv_filmmaker world exposure auto quiet");
				c.act.Run("mirv_filmmaker world exposure adapt %s quiet", autoOn ? "off" : "on");
			}
		}
		if (envLighting) {
			Clim(c, col, K::ExposureBias);
		} else {
			const Def d = { -1, TX("Exposure bias"), -4.0f, 4.0f, 2, " EV", false,
				TX("Shifts the target brightness up or down in stops while adapting.") };
			float v = 0.0f;
			if (ValueRow(col, "exposurebias_world", d, m.exposureComp, v, autoOn))
				c.act.Run("mirv_filmmaker world exposure compensation %.2f quiet", (double)v);
		}
		const bool pinned = m.exposurePinned > 0.0f;
		const char* note = "";
		if (autoOn && pinned) note = T("Exposure is pinned on Look > Sun & exposure, so this is paused. Press Auto exposure there to release it.");
		else if (autoOn) note = TF("Adapting \xC2\xB7 exposure {0}", m.exposureAdapted > 0.0f ? Fmt("%.2f", (double)m.exposureAdapted) : "-");
		Status(col, note);
	}
}

// ---------------------------------------------------------------------------------------------- fog

void FogCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
	if (Group(c, col, "config.look.fog.fog", T("Fog"), true)) {
		SubHead(col, T("Height fog"));
		ClimSwitch(c, col, "alyx", TX("Half-Life: Alyx fog"), K::AlyxFog,
			TX("Height fog in the style of Half-Life: Alyx: clear up close, with drifting air currents. Weather presets use it too while it is on."));
		Clim(c, col, K::FogDensity);
		Clim(c, col, K::FogStart);
		Clim(c, col, K::FogRange);
		Clim(c, col, K::FogHeight);
		Clim(c, col, K::FogNoise);
		float rgb[3];
		if (Colour(col, "fogcolor", TX("Height fog color"), m.fogColor, 1.0f, rgb)) {
			static const char* const keys[3] = { "fogR", "fogG", "fogB" };
			WriteColour(c, "set", keys, rgb);
		}
		SubHead(col, T("Light"));
		ClimSwitch(c, col, "shafts", TX("Light shafts"), K::LightShafts,
			TX("Sunlight through gaps in the map draws rays in the height fog, and buildings shade it. Uses the map\xE2\x80\x99s own sun unless the Sky card moves it. Ground fog has its own Shadows slider."));
		Clim(c, col, K::FogLightIntensity);
		Clim(c, col, K::Scatter);
	}
	const bool groundOn = m.On(K::Enabled) && m.v[K::GroundFog] > 0.0f;
	if (Group(c, col, "config.look.fog.ground", T("Ground fog"), false, groundOn ? T("On") : T("Off"))) {
		// A look is only a starting point: every value it sets is a slider below.
		const char* looks[2] = { T("Street mist"), T("Thick sheet") };
		const int pick = ActionPick(col, "groundlooks", T("Start from"), looks, 2);
		if (pick >= 0) {
			EnsureEnabled(c);
			if (pick == 0) { ApplyPairs(c, "climate", kMistClimate); ApplyPairs(c, "set", kMistScene); }
			else ApplyPairs(c, "climate", kSheetClimate);
		}
		// Ground fog's own switch: off holds the density (pass-off), on brings it back (1 the first time).
		if (SwitchPress(col, "groundfog", TX("Ground fog"), groundOn,
			TX("Off keeps every setting below. The switch in the card header is the height fog."))) {
			if (groundOn) {
				s.groundFogMemo = m.v[K::GroundFog];
				Env(c, "pass-off groundFog 0");
				Just j;
				j.Set("groundFog", 0.0f);
				ReleaseIfIdle(c, &j);
			} else {
				EnsureEnabled(c);
				const float held = m.hasHeld[K::GroundFog] ? m.held[K::GroundFog] : 0.0f;
				Env(c, "climate groundFog %s", NumG(s.groundFogMemo != 0.0f ? s.groundFogMemo : (held != 0.0f ? held : 1.0f)));
			}
		}
		Clim(c, col, K::GroundFog);
		Clim(c, col, K::GroundFogCoverage);
		Clim(c, col, K::GroundFogHeight);
		SubHead(col, T("Shape"));
		Clim(c, col, K::GroundFogSoftness);
		Clim(c, col, K::GroundFogWisps);
		Clim(c, col, K::GroundFogWispSize);
		Clim(c, col, K::GroundFogStreak);
		Clim(c, col, K::GroundFogDetail);
		Clim(c, col, K::GroundFogBillowSize);
		SubHead(col, T("Light"));
		{
			const float cur[3] = { m.v[K::GroundFogColorR], m.v[K::GroundFogColorG], m.v[K::GroundFogColorB] };
			float rgb[3];
			if (Colour(col, "groundcolor", TX("Ground fog color"), cur, 1.0f, rgb)) {
				static const char* const keys[3] = { "groundFogColorR", "groundFogColorG", "groundFogColorB" };
				WriteColour(c, "climate", keys, rgb);
			}
		}
		Clim(c, col, K::GroundFogSun);
		Clim(c, col, K::GroundFogShade);
		Clim(c, col, K::GroundFogShadows);
		{
			const float cur[3] = { m.v[K::GroundFogShadeR], m.v[K::GroundFogShadeG], m.v[K::GroundFogShadeB] };
			float rgb[3];
			if (Colour(col, "shadecolor", TX("Shade color"), cur, 1.0f, rgb)) {
				static const char* const keys[3] = { "groundFogShadeR", "groundFogShadeG", "groundFogShadeB" };
				WriteColour(c, "climate", keys, rgb);
			}
		}
		SubHead(col, T("Motion"));
		Clim(c, col, K::GroundFogFlow);
		Clim(c, col, K::GroundFogPushSize);
		Clim(c, col, K::GroundFogRecovery);
		Clim(c, col, K::GroundFogSwirl);
		Clim(c, col, K::GroundFogWind);
		Clim(c, col, K::GroundFogWindAngle);
		Clim(c, col, K::GroundFogChurn);
		// A test view, not part of the look: it never appears in an EXR.
		if (SwitchPress(col, "simview", TX("Show sim view"), m.groundFogView,
			TX("Shows the ground fog from above in a corner of the screen. Dark is cleared fog, bright is thick fog, blue is moving air, orange dots are players and green is the camera.")))
			Env(c, "groundfog-view toggle");
	}
}

// ---------------------------------------------------------------------------------------------- weather

void WeatherCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();

	// The weather presets sit above the groups, one click from any of them.
	{
		static const char* const words[6] = { "clear", "rain", "snow", "ash", "sand", "sandstorm" };
		const char* labels[6] = { T("Clear##weather"), T("Rain"), T("Snow"), T("Ash"), T("Sand"), T("Sandstorm") };
		int selected = -1;
		const bool sandstorm = m.weather.type == 7 && m.On(K::Enabled) && m.v[K::GroundFog] > 0.15f && m.v[K::FogDensity] > 0.35f;
		if (sandstorm) selected = 5;
		else if (m.weather.type == 0) selected = 0;
		else if (m.weather.type == 1) selected = 1;
		else if (m.weather.type == 2) selected = 2;
		else if (m.weather.type == 3) selected = 3;
		else if (m.weather.type == 7) selected = 4;
		const int pick = CfgCam::OptionGrid(col, "modes", T("Weather"), labels, 6, 3, selected, true, nullptr, 0,
			TX("Pick a weather preset. Rain, Snow, Sand and Sandstorm also set their ground coating; Sandstorm turns height and floor fog dusty yellow. Clear stops everything."));
		if (pick >= 0) ChooseWeather(c, words[pick]);
	}

	if (Group(c, col, kWeatherGroups[0], T("General"), true)) {
		{
			const Def d = { -1, TX("Intensity"), 0, 100, 0, "%", true, TX("Amount of rain, snow or other particles.") };
			float v = 0.0f;
			if (ValueRow(col, "count", d, (float)m.weather.count / 60.0f, v)) {
				EnsureEnabled(c);
				Env(c, "weather set count %d", (int)std::lround(v * 60.0f));
			}
		}
		{
			const Def d = { -1, TX("Fall speed"), 0, 1500, 0, "u/s", false, TX("How fast they fall.") };
			float v = 0.0f;
			if (ValueRow(col, "speed", d, m.weather.speed, v)) {
				EnsureEnabled(c);
				Env(c, "weather set speed %s", NumQ(v, 0));
			}
		}
		const float speed = std::sqrt(m.weather.windX * m.weather.windX + m.weather.windY * m.weather.windY);
		if (speed > 0.01f) {
			float dir = std::atan2(m.weather.windY, m.weather.windX) * 180.0f / 3.14159265f;
			s.windDirection = std::fmod(dir + 360.0f, 360.0f);
		}
		{
			const Def d = { -1, TX("Wind speed"), 0, 500, 0, "u/s", false, nullptr };
			float v = 0.0f;
			if (ValueRow(col, "wind", d, speed, v)) {
				EnsureEnabled(c);
				Env(c, "weather wind %s %s", NumQ(v, 0), NumG(s.windDirection));
				// The same wind sways placed trees and grass (Foliage wind below follows).
				c.act.Run("mirv_filmmaker props wind %d", (int)std::lround(std::min(200.0f, v * 0.4f)));
			}
		}
		{
			const Def d = { -1, TX("Wind direction"), 0, 360, 0, "\xC2\xB0", false, nullptr };
			float v = 0.0f;
			if (ValueRow(col, "winddir", d, s.windDirection, v)) {
				s.windDirection = v;
				EnsureEnabled(c);
				Env(c, "weather wind %s %s", NumG(speed), NumQ(v, 0));
			}
		}
		Clim(c, col, K::Gusts);
		{
			const Def d = { -1, TX("Foliage wind"), 0, 200, 0, "", false,
				TX("How hard the wind sways placed trees, plants and grass. 0 leaves them to their own gentle sway. They move while the demo plays.") };
			float v = 0.0f;
			if (ValueRow(col, "foliage", d, m.foliageWind, v)) c.act.Run("mirv_filmmaker props wind %s", NumQ(v, 0));
		}
		SubHead(col, T("Ground drift"));
		Clim(c, col, K::GustDensity);
		Clim(c, col, K::GustHeight);
		Clim(c, col, K::GustWisps);
		Clim(c, col, K::GustFloor);
		SubHead(col, T("Particles"));
		Clim(c, col, K::ParticleOpacity);
		Clim(c, col, K::Turbulence);
		Clim(c, col, K::ParticleLight);
		Clim(c, col, K::Softness);
		SubHead(col, T("Area"));
		Clim(c, col, K::MaskScale);
		Clim(c, col, K::SurfaceRadius);
	}

	if (Group(c, col, kWeatherGroups[1], T("Rain"), false)) {
		Clim(c, col, K::Wet);
		Clim(c, col, K::Puddles);
		Clim(c, col, K::Ripple);
		Clim(c, col, K::ReflectionRoughness);
		Clim(c, col, K::Streak);
		Clim(c, col, K::RainTexture);
	}

	if (Group(c, col, kWeatherGroups[2], T("Snow"), false)) {
		Clim(c, col, K::Snow);
		Clim(c, col, K::SnowDepth);
		Clim(c, col, K::ParticleDetail);
		ClimSwitch(c, col, "snowprops", TX("Snow on props"), K::SnowProps,
			TX("Coats props like cars, crates and barrels. Off keeps snow on walkable ground and wall bases."));
	}

	if (Group(c, col, kWeatherGroups[3], T("Sand"), false)) {
		{
			const char* labels[4] = { T("Dusty Mix"), T("Cracked Crust"), T("Pebbly Grit"), T("Trampled") };
			const int sel = std::clamp((int)std::lround(m.v[K::SandStyle]), 0, 3);
			const int pick = CfgCam::OptionGrid(col, "sandstyle", T("Sand texture"), labels, 4, 2, sel, true, nullptr, 0,
				TX("The sand\xE2\x80\x99s surface. Dusty Mix blends the other three; Cracked Crust is packed sand with a dry, cracked top; Pebbly Grit is gritty sand strewn with small stones; Trampled is soft sand churned with old tracks."));
			if (pick >= 0) {
				EnsureEnabled(c);
				Env(c, "climate sandStyle %d", pick);
			}
		}
		Clim(c, col, K::SandHarmonize);
		Clim(c, col, K::Sand);
		Clim(c, col, K::SandDepth);
		Clim(c, col, K::Tumbleweeds);
		ClimSwitch(c, col, "sandprops", TX("Sand on props"), K::SandProps,
			TX("Coats props like cars, crates and barrels. Off keeps sand on walkable ground and wall bases."));
		SubHead(col, T("Sandstorm"));
		{
			const char* names[2] = { T("Sand breeze"), T("Sandstorm") };
			const int pick = ActionPick(col, "sandpreset", T("Sandstorm preset"), names, 2);
			if (pick == 0) ChooseWeather(c, "sand");
			else if (pick == 1) ChooseWeather(c, "sandstorm");
		}
		{
			const Def d = { -1, TX("Sandstorm fog"), 0, 6, 2, "", true, TX("Density of the regular height fog during a sandstorm. Shared with the Fog card.") };
			float v = 0.0f;
			if (ValueRow(col, "sandfog", d, m.v[K::FogDensity], v)) {
				EnsureEnabled(c);
				Env(c, "climate fogDensity %s", NumQ(v, 2));
			}
		}
		{
			const Def d = { -1, TX("Floor sand fog"), 0, 4, 2, "", true, TX("Density of the low yellow floor fog during a sandstorm. Shared with Ground fog on the Fog card.") };
			float v = 0.0f;
			if (ValueRow(col, "floorfog", d, m.v[K::GroundFog], v)) {
				EnsureEnabled(c);
				Env(c, "climate groundFog %s", NumQ(v, 2));
			}
		}
	}

	if (Group(c, col, kWeatherGroups[4], T("Storm"), false)) {
		ClimSwitch(c, col, "lightning", TX("Lightning"), K::Storm, TX("Bolts, cloud flashes and the light they throw on the map."));
		Clim(c, col, K::StormStrength);
		Clim(c, col, K::StormInterval);
		Clim(c, col, K::StormRadius);
		const char* labels[1] = { T("Place at camera") };
		if (ButtonRow(col, "stormcenter", T("Storm center"), labels, 1) == 0) {
			EnsureEnabled(c);
			Env(c, "storm-center");
		}
	}
}

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
