// Config › Look: the Environment's own cards (the added renderer): the scene preset, Looks, Sky,
// Lighting, Fog and Weather. Ported from Panorama/ConfigHudClimateJs.h, ConfigHudEnvironmentTabJs.h
// (precipitation) and ConfigHudEnvironmentStateJs.h (the scene preset menu): the same rows in the same
// order, the same ranges and the same console line behind each. The Panorama cards' pages (Fog and
// Ground fog; General, Rain, Snow, Sand and Storm) are groups here; picking a weather opens its group,
// as it turned the page.

#include "LookScene.h"
#include "LookUi.h"

namespace Filmmaker {
namespace Ui {
namespace Look {

using K = LookModel::Key;

namespace {

// A scene value row (`environment set <key> <value>`): exposure. Never enables the renderer, as the
// Panorama envSceneSlider did not.
void SceneSlider(PanelCtx& c, Column& col, const char* id, const char* label, const char* key, float cur, float lo, float hi,
	const char* tip, float defVal = 1.0f) {
	const Def d = { -1, label, lo, hi, 2, "", false, tip };
	float v = 0.0f;
	if (ValueRow(col, id, d, cur, v, true, true, defVal)) Env(c, "set %s %s", key, NumQ(v, 2));
}

bool ContainsNoCase(const std::string& hay, const char* needle) {
	if (!needle || !*needle) return true;
	const size_t nLen = strlen(needle);
	if (nLen > hay.size()) return false;
	for (size_t i = 0; i + nLen <= hay.size(); ++i) {
		bool ok = true;
		for (size_t j = 0; j < nLen; ++j) {
			unsigned char a = (unsigned char)hay[i + j], b = (unsigned char)needle[j];
			if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
			if (a != b) { ok = false; break; }
		}
		if (ok) return true;
	}
	return false;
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
		if (m.presetDirty) NoteRow(col, T("Modified since last save"), Ink::Warn);
		if (m.presets.empty()) {
			NoteRow(col, T("No saved presets yet."), Ink::Muted);
		} else {
			if (m.presets.size() >= 6) {
				const Rect frow = col.Row();
				SearchField("presetfilter", frow, s.presetFilter, (int)sizeof(s.presetFilter), T("Search"), nullptr);
			} else if (s.presetFilter[0]) {
				s.presetFilter[0] = 0;
			}
			// One row per preset: active checkmark + clickable name, Load, and Delete (asks below).
			ImDrawList* dl = ImGui::GetWindowDrawList();
			const float h = S(Surf().controlH), gap = S(6.0f);
			int shown = 0;
			ImGui::PushID("presets");
			for (size_t i = 0; i < m.presets.size(); ++i) {
				const std::string& name = m.presets[i];
				if (!ContainsNoCase(name, s.presetFilter)) continue;
				++shown;
				const char* loadLabel = T("Load");
				const float lw = ButtonWidth(loadLabel);
				const float dw = h;
				const bool current = name == m.presetSaved;
				const float checkW = current ? S(18.0f) : 0.0f;
				// The name wraps (a long one makes its row taller; it is never cut).
				const float textW = std::max(S(40.0f), col.Right() - col.Left() - checkW - lw - dw - gap * 2.0f - S(4.0f));
				const char* starts[4];
				const char* ends[4];
				const int nl = std::max(1, WrapLines(FontRole::BodyStrong, name.c_str(), textW, starts, ends, 4));
				const float lineH = TextSize(FontRole::BodyStrong, "Ag").y;
				const Rect row = col.Row(std::max(Metric::RowH, (nl * lineH + S(8.0f)) / Scale()));
				const float y = row.Center().y - h * 0.5f;
				ImGui::PushID((int)i);
				const Rect nameHit(row.min.x, row.min.y, row.max.x - lw - dw - gap * 2.0f, row.max.y);
				const ImGuiID nid = ImGui::GetID("pick");
				ImGui::ItemAdd(ImRect(nameHit.min, nameHit.max), nid);
				bool nhov = false, nheld = false;
				const bool nameClicked = ImGui::ButtonBehavior(ImRect(nameHit.min, nameHit.max), nid, &nhov, &nheld);
				if (nhov) dl->AddRectFilled(nameHit.min, nameHit.max, Surf().cardHover, S(Surf().controlRadius));
				if (current)
					DrawIcon(dl, Icon::Check, ImVec2(row.min.x + S(7.0f), row.Center().y), S(12.0f), Tone::Environment, kIconStrokeStrong);
				const ImU32 ink = current ? Tone::Environment : (nhov ? Ink::Strong : Ink::Body);
				float ty = row.Center().y - nl * lineH * 0.5f;
				for (int l = 0; l < nl; ++l, ty += lineH)
					Text(dl, FontRole::BodyStrong, ImVec2(row.min.x + checkW, ty), ink, starts[l], ends[l]);
				float x = row.max.x;
				// The bin only asks: "Delete for good" sits down beside "Keep it", away from this spot.
				if (IconButton("delete", Rect(x - dw, y, x, y + h), Icon::Trash, ButtonKind::Quiet)) s.deleteArmed = name;
				Tooltip(T("Delete this preset"));
				x -= dw + gap;
				if (Button("load", Rect(x - lw, y, x, y + h), loadLabel, ButtonKind::Quiet) || nameClicked) {
					snprintf(s.presetName, sizeof(s.presetName), "%s", name.c_str());
					Env(c, "load \"%s\"", name.c_str());
					s.deleteArmed.clear();
				}
				ImGui::PopID();
			}
			ImGui::PopID();
			if (shown == 0 && s.presetFilter[0]) {
				if (EmptyState("presetnomatch", col, Icon::Search, T("No matches"), nullptr, T("Clear search")))
					s.presetFilter[0] = 0;
			}
			if (!s.deleteArmed.empty()) {
				NoteRow(col, TF("Delete {0}? The file is removed; the look on screen stays.", s.deleteArmed.c_str()), Ink::Warn);
				const char* dlabels[2] = { T("Delete for good"), T("Keep it") };
				const ButtonKind dkinds[2] = { ButtonKind::DangerFill, ButtonKind::Quiet };
				const int dhit = ButtonsRow("presetdeleteconfirm", col, nullptr, dlabels, dkinds, 2);
				if (dhit == 0) {
					Env(c, "delete \"%s\"", s.deleteArmed.c_str());
					s.deleteArmed.clear();
				} else if (dhit == 1) {
					s.deleteArmed.clear();
				}
			}
		}
		const char* tools[2] = { T("Refresh list"), T("Reload map geometry") };
		const int hit = ButtonRow(col, "presettools", nullptr, tools, 2);
		if (hit == 0) Env(c, "rescan");
		else if (hit == 1) Env(c, "reload-geometry");
	}
	if (Group(c, col, "config.look.presets.looks", T("Starting looks"), true)) {
		static const char* const words[3] = { "storm", "winter", "sandstorm" };
		const char* names[3] = { T("Storm"), T("Winter"), T("Sandstorm") };
		const int pick = OptionChips("looks", col, T("Start from"), names, 3, -1);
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

// ---------------------------------------------------------------------------------------------- fog

void FogCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
	if (Group(c, col, "config.look.fog.fog", T("Fog"), true)) {
		Clim(c, col, K::FogDensity);
		Clim(c, col, K::FogStart);
		Clim(c, col, K::FogHeight);
		float rgb[3];
		if (Colour(col, "fogcolor", TX("Height fog color"), m.fogColor, 1.0f, rgb)) {
			static const char* const keys[3] = { "fogR", "fogG", "fogB" };
			WriteColour(c, "set", keys, rgb);
		}
		ClimSwitch(c, col, "shafts", TX("Light shafts"), K::LightShafts,
			TX("Sunlight through gaps in the map draws rays in the fog, and buildings shade it. Ground fog has its own Shadows slider."));
		bool& moreOpen = c.Flag("config.look.fog.more", false);
		const char* sum = Fmt("%.0fu%s%.2f", (double)m.v[K::FogRange], kDot, (double)m.v[K::Scatter]);
		if (SectionHeader("fogmore", col, T("More settings"), moreOpen, moreOpen ? nullptr : sum)) c.ui.Touch();
		if (moreOpen) {
			ClimSwitch(c, col, "alyx", TX("Half-Life: Alyx fog"), K::AlyxFog,
				TX("Height fog in the style of Half-Life: Alyx: clear up close, with drifting air currents. Weather presets use it too while it is on."));
			Clim(c, col, K::FogRange);
			Clim(c, col, K::FogNoise);
			SubHead(col, T("Light"));
			Clim(c, col, K::FogLightIntensity);
			Clim(c, col, K::Scatter);
		}
	}
	const bool groundOn = m.On(K::Enabled) && m.v[K::GroundFog] > 0.0f;
	if (Group(c, col, "config.look.fog.ground", T("Ground fog"), false, groundOn ? T("On") : T("Off"))) {
		// 1-click starting points: every value it sets is a slider below.
		const char* looks[2] = { T("Street mist"), T("Thick sheet") };
		const int pick = ButtonRow(col, "groundlooks", T("Start from"), looks, 2);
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
		{
			const float cur[3] = { m.v[K::GroundFogColorR], m.v[K::GroundFogColorG], m.v[K::GroundFogColorB] };
			float rgb[3];
			if (Colour(col, "groundcolor", TX("Ground fog color"), cur, 1.0f, rgb)) {
				static const char* const keys[3] = { "groundFogColorR", "groundFogColorG", "groundFogColorB" };
				WriteColour(c, "climate", keys, rgb);
			}
		}
		bool& shapeOpen = c.Flag("config.look.fog.ground.shape", false);
		const char* shapeSum = Fmt("%.2f%s%.2f", (double)m.v[K::GroundFogSoftness], kDot, (double)m.v[K::GroundFogDetail]);
		if (SectionHeader("gfshape", col, T("Shape"), shapeOpen, shapeOpen ? nullptr : shapeSum)) c.ui.Touch();
		if (shapeOpen) {
			Clim(c, col, K::GroundFogSoftness);
			Clim(c, col, K::GroundFogWisps);
			Clim(c, col, K::GroundFogWispSize);
			Clim(c, col, K::GroundFogStreak);
			Clim(c, col, K::GroundFogDetail);
			Clim(c, col, K::GroundFogBillowSize);
		}
		bool& lightOpen = c.Flag("config.look.fog.ground.light", false);
		const char* lightSum = Fmt("%.2f%s%.2f", (double)m.v[K::GroundFogSun], kDot, (double)m.v[K::GroundFogShade]);
		if (SectionHeader("gflight", col, T("Light"), lightOpen, lightOpen ? nullptr : lightSum)) c.ui.Touch();
		if (lightOpen) {
			Clim(c, col, K::GroundFogSun);
			Clim(c, col, K::GroundFogShade);
			Clim(c, col, K::GroundFogShadows);
			const float cur[3] = { m.v[K::GroundFogShadeR], m.v[K::GroundFogShadeG], m.v[K::GroundFogShadeB] };
			float rgb[3];
			if (Colour(col, "shadecolor", TX("Shade color"), cur, 1.0f, rgb)) {
				static const char* const keys[3] = { "groundFogShadeR", "groundFogShadeG", "groundFogShadeB" };
				WriteColour(c, "climate", keys, rgb);
			}
		}
		bool& motionOpen = c.Flag("config.look.fog.ground.motion", false);
		const char* motionSum = Fmt("%.0fu/s%s%.1fs", (double)m.v[K::GroundFogWind], kDot, (double)m.v[K::GroundFogRecovery]);
		if (SectionHeader("gfmotion", col, T("Motion"), motionOpen, motionOpen ? nullptr : motionSum)) c.ui.Touch();
		if (motionOpen) {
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
}

// ---------------------------------------------------------------------------------------------- weather

void WeatherCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();

	// The weather presets sit above the groups, one click from any of them (ButtonKind::Toggled).
	{
		static const char* const words[6] = { "clear", "rain", "snow", "ash", "sand", "sandstorm" };
		const char* labels[6] = { T("Clear##weather"), T("Rain"), T("Snow"), T("Ash"), T("Sand"), T("Sandstorm") };
		const char* tip = T("Pick a weather preset. Rain, Snow, Sand and Sandstorm also set their ground coating; Sandstorm turns height and floor fog dusty yellow. Clear stops everything.");
		const char* tips[6] = { tip, tip, tip, tip, tip, tip };
		int selected = -1;
		const bool sandstorm = m.weather.type == 7 && m.On(K::Enabled) && m.v[K::GroundFog] > 0.15f && m.v[K::FogDensity] > 0.35f;
		if (sandstorm) selected = 5;
		else if (m.weather.type == 1) selected = 1;
		else if (m.weather.type == 0) selected = 0;
		else if (m.weather.type == 2) selected = 2;
		else if (m.weather.type == 3) selected = 3;
		else if (m.weather.type == 7) selected = 4;
		const int pick = OptionChips("modes", col, T("Weather"), labels, 6, selected, true, nullptr, tips);
		if (pick >= 0) ChooseWeather(c, words[pick]);
	}

	if (Group(c, col, kWeatherGroups[0], T("General"), true)) {
		{
			const Def d = { -1, TX("Intensity"), 0, 100, 0, "%", true, TX("Amount of rain, snow or other particles.") };
			float v = 0.0f;
			if (ValueRow(col, "count", d, (float)m.weather.count / 60.0f, v, true, true, 30.0f)) {
				EnsureEnabled(c);
				Env(c, "weather set count %d", (int)std::lround(v * 60.0f));
			}
		}
		{
			const Def d = { -1, TX("Fall speed"), 0, 1500, 0, "u/s", false, TX("How fast they fall.") };
			float v = 0.0f;
			if (ValueRow(col, "speed", d, m.weather.speed, v, true, true, 600.0f)) {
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
			if (ValueRow(col, "wind", d, speed, v, true, true, 40.0f)) {
				EnsureEnabled(c);
				Env(c, "weather wind %s %s", NumQ(v, 0), NumG(s.windDirection));
				// The same wind sways placed trees and grass (Foliage wind below follows).
				c.act.Run("mirv_filmmaker props wind %d", (int)std::lround(std::min(200.0f, v * 0.4f)));
			}
		}
		{
			const Def d = { -1, TX("Wind direction"), 0, 360, 0, "\xC2\xB0", false, nullptr };
			float v = 0.0f;
			if (ValueRow(col, "winddir", d, s.windDirection, v, true, true, 0.0f)) {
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
			if (ValueRow(col, "foliage", d, m.foliageWind, v, true, true, 0.0f)) c.act.Run("mirv_filmmaker props wind %s", NumQ(v, 0));
		}
		{
			const Def d = { -1, TX("Wind debris"), 0.0f, 1.0f, 2, "", true,
				TX("GPU wind-blown leaves and dust motes with roof collision and shadow interaction (active with Ray Tracing).") };
			float v = 0.0f;
			if (ValueRow(col, "rtdebris", d, m.rt.debris, v, m.rt.Active()))
				c.act.Run("mirv_rt debris %s", NumQ(v, 2));
		}
		bool& driftOpen = c.Flag("config.look.wx.general.drift", false);
		const char* driftSum = Fmt("%.2f%s%.2f", (double)m.v[K::GustDensity], kDot, (double)m.v[K::GustFloor]);
		if (SectionHeader("wxdrift", col, T("Ground drift"), driftOpen, driftOpen ? nullptr : driftSum)) c.ui.Touch();
		if (driftOpen) {
			Clim(c, col, K::GustDensity);
			Clim(c, col, K::GustHeight);
			Clim(c, col, K::GustWisps);
			Clim(c, col, K::GustFloor);
		}
		bool& partOpen = c.Flag("config.look.wx.general.particles", false);
		const char* partSum = Fmt("%.2f%s%.2f", (double)m.v[K::ParticleOpacity], kDot, (double)m.v[K::Turbulence]);
		if (SectionHeader("wxparticles", col, T("Particles"), partOpen, partOpen ? nullptr : partSum)) c.ui.Touch();
		if (partOpen) {
			Clim(c, col, K::ParticleOpacity);
			Clim(c, col, K::Turbulence);
			Clim(c, col, K::ParticleLight);
			Clim(c, col, K::Softness);
		}
		bool& areaOpen = c.Flag("config.look.wx.general.area", false);
		const char* areaSum = m.v[K::SurfaceRadius] > 0.0f ? Fmt("%.0fu", (double)m.v[K::SurfaceRadius]) : T("Off");
		if (SectionHeader("wxarea", col, T("Area"), areaOpen, areaOpen ? nullptr : areaSum)) c.ui.Touch();
		if (areaOpen) {
			Clim(c, col, K::MaskScale);
			Clim(c, col, K::SurfaceRadius);
		}
	}

	if (Group(c, col, kWeatherGroups[1], T("Rain"), false)) {
		{
			int eng = m.rt.useEngineRain ? 0 : 1;
			const char* labels[2] = { T("Engine overlay"), T("DXR particles") };
			if (SegmentedRow("rtraineng", col, T("Rain renderer"), labels, 2, eng))
				c.act.Run("mirv_rt rain_engine %s", eng == 0 ? "engine" : "dxr");
			Tooltip(T("Engine overlay uses SourceMVM\xE2\x80\x99s unified weather overlay; DXR particles uses GPU roof-occluded ray-traced rain streaks."));
		}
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
			const char* tip = T("The sand\xE2\x80\x99s surface. Dusty Mix blends the other three; Cracked Crust is packed sand with a dry, cracked top; Pebbly Grit is gritty sand strewn with small stones; Trampled is soft sand churned with old tracks.");
			const char* tips[4] = { tip, tip, tip, tip };
			const int sel = std::clamp((int)std::lround(m.v[K::SandStyle]), 0, 3);
			const int pick = OptionChips("sandstyle", col, T("Sand texture"), labels, 4, sel, true, nullptr, tips);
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
			const int pick = ButtonRow(col, "sandpreset", T("Sandstorm preset"), names, 2);
			if (pick == 0) ChooseWeather(c, "sand");
			else if (pick == 1) ChooseWeather(c, "sandstorm");
		}
		{
			const Def d = { -1, TX("Sandstorm fog"), 0, 6, 2, "", true, TX("Density of the regular height fog during a sandstorm. Shared with the Fog card.") };
			float v = 0.0f;
			if (ValueRow(col, "sandfog", d, m.v[K::FogDensity], v, true, true, 0.0f)) {
				EnsureEnabled(c);
				Env(c, "climate fogDensity %s", NumQ(v, 2));
			}
		}
		{
			const Def d = { -1, TX("Floor sand fog"), 0, 4, 2, "", true, TX("Density of the low yellow floor fog during a sandstorm. Shared with Ground fog on the Fog card.") };
			float v = 0.0f;
			if (ValueRow(col, "floorfog", d, m.v[K::GroundFog], v, true, true, 0.0f)) {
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

// ---------------------------------------------------------------------------------------------- ray tracing

namespace {

struct RtChoice {
	const char* token;
	const char* label;
};

const RtChoice kRtEngines[] = {
	{ "off",       TX("Off (Native CS2)") },
	{ "raster_gi", TX("Raster + GI (Eevee)") },
	{ "hybrid",    TX("Hybrid RT") },
	{ "full",      TX("Full RT") },
	{ "offline",   TX("Offline Path Traced (Cycles)") },
};

const RtChoice kRtDebugStages[] = {
	{ "none",         TX("None") },
	{ "gbuffer",      TX("G-Buffer") },
	{ "direct",       TX("Direct only") },
	{ "rtgi",         TX("RTGI only") },
	{ "reflections",  TX("Reflections only") },
	{ "debug_albedo", TX("Debug: Albedo") },
	{ "debug_normal", TX("Debug: Normal") },
	{ "debug_mat",    TX("Debug: Material") },
};

const RtChoice kRtPresets[] = {
	{ "perf",     TX("Perf") },
	{ "balanced", TX("Balanced") },
	{ "high",     TX("High") },
	{ "offline",  TX("Offline") },
};

const RtChoice kRtHdriPresets[] = {
	{ "golden",   TX("Golden") },
	{ "storm",    TX("Storm") },
	{ "overcast", TX("Overcast") },
};

const RtChoice kRtTonemaps[] = {
	{ "agx",        TX("AgX") },
	{ "agx_punchy", TX("AgX Punchy") },
	{ "aces",       TX("ACES") },
	{ "neutral",    TX("PBR Neutral") },
};

const RtChoice kRtShutterKernels[] = {
	{ "box",       TX("Box") },
	{ "tent",      TX("Tent") },
	{ "trapezoid", TX("Trapezoid") },
};

const RtChoice kRtDenoisers[] = {
	{ "auto",    TX("Auto") },
	{ "dlss_rr", TX("DLSS Ray Reconstruction") },
	{ "fsr_rr",  TX("FSR Ray Regeneration") },
	{ "svgf_v2", TX("Crisp SVGF v2") },
};

const RtChoice kRtDenoiserQualities[] = {
	{ "dlaa",        TX("Native (DLAA)") },
	{ "quality",     TX("Quality") },
	{ "balanced",    TX("Balanced") },
	{ "performance", TX("Performance") },
};

template <size_t N>
int FindRtChoice(const RtChoice (&choices)[N], const std::string& token, int fallback = 0) {
	for (size_t i = 0; i < N; ++i) {
		if (token == choices[i].token) return static_cast<int>(i);
	}
	return fallback;
}

int CountReadyBits(unsigned int mask) {
	int n = 0;
	for (unsigned int b = mask & 0xFFFu; b != 0u; b >>= 1u) {
		if ((b & 1u) != 0u) ++n;
	}
	return n;
}

int CountUiPasses(unsigned int fm) {
	using R = M::RtLighting;
	int n = 0;
	if ((fm & R::kFeatDirectShadows) != 0u) ++n;
	if ((fm & R::kFeatRtgi) != 0u) ++n;
	if ((fm & R::kFeatReflections) != 0u) ++n;
	if ((fm & R::kFeatGlass) != 0u) ++n;
	if ((fm & R::kFeatVolumetrics) != 0u) ++n;
	if ((fm & R::kFeatSky) != 0u) ++n;
	if ((fm & R::kFeatPost) != 0u) ++n;
	return n;
}

std::string FileBaseName(const std::string& path) {
	const size_t pos = path.find_last_of("/\\");
	return (pos == std::string::npos) ? path : path.substr(pos + 1);
}

bool IsDebugStageMode(const std::string& mode) {
	return !mode.empty() && mode != "off" && mode != "full";
}

// One slider that drives `mirv_rt <command> <value>`.
void RtSkyRow(PanelCtx& c, Column& col, const char* id, const char* command, float value, const Def& d) {
	float v = 0.0f;
	if (ValueRow(col, id, d, value, v))
		c.act.Run("mirv_rt %s %s", command, NumQ(v, d.decimals));
}

} // namespace

std::string RayTracingSummary(const M& m) {
	const M::RtLighting& rt = m.rt;
	if (!rt.Active()) {
		if (!m.skyCurrent.empty()) return TF("Off \xC2\xB7 {0}", ActiveSkyLabel(m));
		return T("Off");
	}
	if (IsDebugStageMode(rt.mode)) {
		const int di = FindRtChoice(kRtDebugStages, rt.mode, 0);
		std::string s = T(kRtDebugStages[di].label);
		const float ms = rt.DisplayMs();
		if (ms > 0.05f) { s += kDot; s += Fmt("%.1f ms", (double)ms); }
		return s;
	}
	const int pi = FindRtChoice(kRtPresets, rt.preset, 1);
	std::string s;
	if (rt.engine == "raster_gi") s = T("Eevee (Raster + GI)");
	else if (rt.engine == "hybrid") s = TF("Hybrid RT \xC2\xB7 {0}/7", CountUiPasses(rt.featureMask));
	else if (rt.engine == "offline") s = TF("Cycles \xC2\xB7 {0} spp", rt.offlineSpp);
	else s = std::string(T("Full RT")) + kDot + T(kRtPresets[pi].label);
	if (rt.engine == "raster_gi") { s += kDot; s += T(kRtPresets[pi].label); }
	const float ms = rt.DisplayMs();
	if (ms > 0.05f) {
		s += kDot;
		s += Fmt("%.1f ms", (double)ms);
	}
	return s;
}

void RayTracingCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	const M::RtLighting& rt = m.rt;
	using R = M::RtLighting;
	if (rt.Active() && !rt.engine.empty() && rt.engine != "off") Local().lastRtEngine = rt.engine;

	// Tab 1: Engine (Eevee-vs-Cycles engine picker, quality tier, sharpness/denoiser, per-pass RT
	// switches, offline Cycles export controls, diagnostics & live GPU telemetry).
	const int engIdx = FindRtChoice(kRtEngines, rt.Active() ? rt.engine : std::string("off"), rt.Active() ? 3 : 0);
	if (Group(c, col, "config.look.rt.engine", T("Engine"), true, T(kRtEngines[engIdx].label))) {
		{
			const char* names[5];
			for (int i = 0; i < 5; ++i) names[i] = T(kRtEngines[i].label);
			const int pick = CfgCam::PickRow(col, "rtengine", T("Render engine"), names, 5, engIdx, T("Off (Native CS2)"), true,
				TX("Raster + GI (Eevee) keeps CS2\xE2\x80\x99s fast native direct lighting and adds ray-traced GI; Hybrid RT lets you toggle individual passes; Full RT replaces all lighting; Offline (Cycles) runs multi-SPP path tracing."));
			if (pick >= 0 && pick < 5) {
				if (pick > 0) Local().lastRtEngine = kRtEngines[pick].token;
				c.act.Run("mirv_rt engine %s", kRtEngines[pick].token);
			}
		}
		{
			const char* names[4];
			for (int i = 0; i < 4; ++i) names[i] = T(kRtPresets[i].label);
			const int sel = FindRtChoice(kRtPresets, rt.preset, 1);
			const int pick = CfgCam::OptionGrid(col, "rtpreset", T("Quality preset"), names, 4, 2, sel, true, nullptr, 0,
				TX("Perf prioritizes high frame rate; Balanced targets 60+ FPS; High raises sample quality; Offline enables unbiased multi-SPP accumulation for exports."));
			if (pick >= 0 && pick < 4) c.act.Run("mirv_rt preset %s", kRtPresets[pick].token);
		}

		SubHead(col, T("Sharpness & denoiser"));
		{
			const bool denEnabled = rt.Active() && rt.engine != "offline";
			const char* names[4];
			for (int i = 0; i < 4; ++i) names[i] = T(kRtDenoisers[i].label);
			const int sel = FindRtChoice(kRtDenoisers, rt.denoiserMode, 0);
			const int pick = CfgCam::PickRow(col, "rtdenoiser", T("Denoiser"), names, 4, sel, T("Auto"), denEnabled,
				TX("Auto selects NVIDIA DLSS Ray Reconstruction on RTX 30/40/50, AMD FSR Ray Regeneration on RDNA 4+, and built-in Crisp SVGF v2 everywhere else."));
			if (pick >= 0 && pick < 4) c.act.Run("mirv_rt denoiser %s", kRtDenoisers[pick].token);
		}
		if (rt.Active()) {
			if (rt.engine == "raster_gi") {
				Status(col, T("Crisp SVGF v2 (Eevee Diffuse-Only)"), Ink::Muted);
			} else if (!rt.denoiserStatus.empty()) {
				const bool aiActive = (rt.denoiserActive == "dlss_rr" || rt.denoiserActive == "fsr_rr");
				Status(col, rt.denoiserStatus.c_str(), aiActive ? Acc().base : Ink::Muted);
			}
		}
		if (rt.dlssMissing) {
			const bool running = rt.dlssDownload == "running";
			const char* labels[1] = { running ? T("Downloading...") : T("Download (48 MB)") };
			const bool enabled[1] = { !running };
			const char* tips[1] = { TX("Gets DLSS Ray Reconstruction from NVIDIA's GitHub page. NVIDIA's license applies.") };
			if (ButtonRow(col, "rtdlssget", T("NVIDIA denoiser"), labels, 1, nullptr, enabled, tips) == 0)
				c.act.Run("mirv_rt denoiser download");
			if (rt.dlssDownload == "failed")
				Status(col, TF("Download failed: {0}", rt.dlssDownloadError.c_str()), Ink::Muted);
		}
		{
			const bool aiSelected = rt.Active() && rt.engine != "raster_gi" && rt.engine != "offline"
				&& (rt.denoiserActive == "dlss_rr" || rt.denoiserActive == "fsr_rr");
			if (aiSelected) {
				const char* names[4];
				for (int i = 0; i < 4; ++i) names[i] = T(kRtDenoiserQualities[i].label);
				const int sel = FindRtChoice(kRtDenoiserQualities, rt.denoiserQuality, 0);
				const int pick = CfgCam::PickRow(col, "rtdenqual", T("AI quality"), names, 4, sel, T("Native (DLAA)"), true,
					TX("Native (DLAA) runs AI Ray Reconstruction at full 1:1 resolution for maximum crispness."));
				if (pick >= 0 && pick < 4) c.act.Run("mirv_rt denoiser_quality %s", kRtDenoiserQualities[pick].token);
			}
		}
		{
			const bool casEnabled = rt.Active() && rt.HasFeat(R::kFeatPost);
			const Def d = { -1, TX("Sharpness (CAS)"), 0.0f, 100.0f, 0, "%", true,
				TX("Perceptual contrast-adaptive sharpening at native resolution. Active when RT Filmic Post & Tone Map is enabled.") };
			float v = 0.0f;
			if (ValueRow(col, "rtsharp", d, rt.sharpness * 100.0f, v, casEnabled))
				c.act.Run("mirv_rt sharpness %s", NumQ(v / 100.0f, 2));
		}
		{
			const bool svgfActive = rt.Active()
				&& (rt.denoiserActive == "svgf_v2" || rt.engine == "raster_gi");
			const Def d = { -1, TX("Denoiser crispness"), 0.0f, 100.0f, 0, "%", false,
				TX("Tunes Crisp SVGF v2 edge preservation: higher keeps fine brick and metal detail; lower smooths dark corners more.") };
			float v = 0.0f;
			if (ValueRow(col, "rtdetail", d, rt.detailPreserve * 100.0f, v, svgfActive))
				c.act.Run("mirv_rt denoiser_detail %s", NumQ(v / 100.0f, 2));
		}

		SubHead(col, T("RT passes"));
		{
			const bool en = rt.Active();
			const bool shadowsOn = rt.AnyFeat(R::kFeatDirectShadows);
			if (SwitchPress(col, "featshadows", TX("RT Direct & Shadows"), shadowsOn,
				TX("Ray-traced soft sun and local lamp shadows. Off keeps CS2\xE2\x80\x99s fast native raster direct lighting."), en))
				c.act.Run("mirv_rt feat shadows %d", shadowsOn ? 0 : 1);
			// The offline preset path traces everything already, so the live choices do nothing there.
			const bool live = en && rt.engine != "offline" && rt.preset != "offline";
			const bool pathShadows = (rt.pathMask & 1u) != 0u;
			if (SwitchPress(col, "pathshadows", TX("Path-traced lamp shadows"), pathShadows,
				TX("Samples every nearby lamp over its full size. Off traces only the strongest ones."), live && shadowsOn))
				c.act.Run("mirv_rt path shadows %d", pathShadows ? 0 : 1);
			const bool giOn = rt.HasFeat(R::kFeatRtgi);
			if (SwitchPress(col, "featgi", TX("RT Global Illumination (RTGI)"), giOn,
				TX("Multi-bounce ray-traced indirect diffuse lighting and contact occlusion."), en))
				c.act.Run("mirv_rt feat rtgi %d", giOn ? 0 : 1);
			const bool pathGi = (rt.pathMask & 2u) != 0u;
			if (SwitchPress(col, "pathgi", TX("Path-traced bounce light"), pathGi,
				TX("Follows each ray through several bounces. Off reuses stored light and runs faster."), live && giOn))
				c.act.Run("mirv_rt path gi %d", pathGi ? 0 : 1);
			const bool reflOn = rt.HasFeat(R::kFeatReflections);
			if (SwitchPress(col, "featrefl", TX("RT Reflections"), reflOn,
				TX("Ray-traced specular and puddle reflections. Off keeps CS2\xE2\x80\x99s native cubemaps (0.00 ms)."), en))
				c.act.Run("mirv_rt feat reflections %d", reflOn ? 0 : 1);
			const bool pathRefl = (rt.pathMask & 4u) != 0u;
			if (SwitchPress(col, "pathrefl", TX("Path-traced reflections"), pathRefl,
				TX("Traces reflections on every surface with up to four bounces. Off traces only shiny surfaces."), live && reflOn))
				c.act.Run("mirv_rt path reflections %d", pathRefl ? 0 : 1);
			const bool glassOn = rt.HasFeat(R::kFeatGlass);
			if (SwitchPress(col, "featglass", TX("RT Glass"), glassOn,
				TX("Denoised ray-traced reflections and refraction on architectural glass windows. Off keeps native CS2 glass."), en))
				c.act.Run("mirv_rt feat glass %d", glassOn ? 0 : 1);
			const bool volOn = rt.HasFeat(R::kFeatVolumetrics);
			if (SwitchPress(col, "featvol", TX("RT Volumetrics"), volOn,
				TX("Froxel volumetric fog and light shafts controlled from Look > Fog. Uses 0.00 ms while Fog is off."), en))
				c.act.Run("mirv_rt feat volumetrics %d", volOn ? 0 : 1);
			const bool skyOn = rt.HasFeat(R::kFeatSky);
			if (SwitchPress(col, "featsky", TX("RT Sky Replacement"), skyOn,
				TX("Draws the physical or HDRI sky dome behind the map. Off keeps CS2\xE2\x80\x99s native skybox while IBL still lights GI."), en))
				c.act.Run("mirv_rt feat sky %d", skyOn ? 0 : 1);
			const bool postOn = rt.HasFeat(R::kFeatPost);
			if (SwitchPress(col, "featpost", TX("RT Filmic Post & Tone Map"), postOn,
				TX("Enables AgX / ACES tone mapping, GPU auto-exposure, optical bloom and CAS sharpening. Off keeps CS2\xE2\x80\x99s native post-processing (default in Eevee)."), en))
				c.act.Run("mirv_rt feat post %d", postOn ? 0 : 1);
		}

		if (rt.engine == "offline" || rt.preset == "offline") {
			SubHead(col, T("Offline path tracing (Cycles)"));
			{
				const Def d = { -1, TX("Samples (SPP)"), 1.0f, 64.0f, 0, "", false,
					TX("Unbiased path-tracing samples accumulated per output frame for offline renders.") };
				float v = 0.0f;
				if (ValueRow(col, "rtspp", d, (float)rt.offlineSpp, v))
					c.act.Run("mirv_rt offline_spp %d", (int)std::lround(v));
			}
			if (SwitchPress(col, "rtprog", TX("Progressive preview"), rt.progressive,
				TX("Accumulates path-traced samples live whenever the camera is still.")))
				c.act.Run("mirv_rt progressive %s", rt.progressive ? "off" : "on");
			{
				const Def d = { -1, TX("Shutter subframes"), 1.0f, 16.0f, 0, "", false,
					TX("Motion-blur subframes integrated across the physical camera shutter.") };
				float v = 0.0f;
				if (ValueRow(col, "rtsub", d, (float)rt.shutterSubframes, v))
					c.act.Run("mirv_rt shutter_subframes %d", (int)std::lround(v));
			}
			{
				const Def d = { -1, TX("Shutter angle"), 0.0f, 360.0f, 0, kDeg, false,
					TX("180\xC2\xB0 is classic cinema motion blur; 0\xC2\xB0 is crisp instantaneous shutter.") };
				float v = 0.0f;
				if (ValueRow(col, "rtshutter", d, rt.shutterAngle, v))
					c.act.Run("mirv_rt shutter_angle %s", NumQ(v, 0));
			}
			{
				const char* names[3];
				for (int i = 0; i < 3; ++i) names[i] = T(kRtShutterKernels[i].label);
				int cur = FindRtChoice(kRtShutterKernels, rt.shutterKernel, 1);
				if (SegmentedRow("rtkernel", col, T("Shutter kernel"), names, 3, cur))
					c.act.Run("mirv_rt shutter_kernel %s", kRtShutterKernels[cur].token);
			}
		}

		SubHead(col, T("Diagnostics"));
		{
			const char* names[8];
			for (int i = 0; i < 8; ++i) names[i] = T(kRtDebugStages[i].label);
			const int dbgIdx = IsDebugStageMode(rt.mode) ? FindRtChoice(kRtDebugStages, rt.mode, 0) : 0;
			const int pick = CfgCam::PickRow(col, "rtdebug", T("Debug stage"), names, 8, dbgIdx, T("None"), true,
				TX("Isolates intermediate G-Buffer or lighting stages for inspection. Pick None to return to your selected engine."));
			if (pick == 0 && dbgIdx != 0) {
				c.act.Run("mirv_rt mode full");
			} else if (pick > 0 && pick < 8) {
				c.act.Run("mirv_rt mode %s", kRtDebugStages[pick].token);
			}
		}
		{
			const char* labels[1] = { T("Reload SM 6.5 shaders") };
			const char* tips[1] = { T("Hot-reloads compiled DXIL shaders from disk without restarting CS2.") };
			if (ButtonRow(col, "rtreload", T("Shaders"), labels, 1, nullptr, nullptr, tips) == 0)
				c.act.Run("mirv_rt reload_shaders");
		}
		if (rt.initialized) {
			const int mods = CountReadyBits(rt.readyMask);
			const float ms = rt.DisplayMs();
			const char* line = rt.Active()
				? (rt.gpuMs > 0.01f
					? Fmt("GPU %.2f ms \xC2\xB7 %.0f MiB VRAM \xC2\xB7 %d/12 modules", (double)rt.gpuMs, (double)rt.vramMiB, mods)
					: Fmt("%.2f ms \xC2\xB7 %.0f MiB VRAM \xC2\xB7 %d/12 modules", (double)ms, (double)rt.vramMiB, mods))
				: Fmt("Idle \xC2\xB7 %.0f MiB VRAM \xC2\xB7 %d/12 modules", (double)rt.vramMiB, mods);
			Status(col, line, rt.Active() ? Acc().base : Ink::Muted);
		} else {
			Status(col, rt.Active() ? T("Initializing DXR 1.1 pipeline\xE2\x80\xA6") : T("DXR 1.1 pipeline stands by until enabled."));
		}
	}

	// Tab 2: Sky & HDRI (quick-look physical skies, Custom/CS2 Skybox library & importer, live
	// 0 ms Orientation & Tint, and RT procedural / native CS2 Clouds).
	if (Group(c, col, "config.look.rt.skybox", T("HDRI & Skybox"), true, ActiveSkyLabel(m))) {
		{
			const char* names[3];
			for (int i = 0; i < 3; ++i) names[i] = T(kRtHdriPresets[i].label);
			const int sel = rt.hdriProcedural ? FindRtChoice(kRtHdriPresets, rt.hdriPreset, -1) : -1;
			const int pick = CfgCam::OptionGrid(col, "rthdri", T("Quick-look sky"), names, 3, 3, sel, true, nullptr, 0,
				TX("Built-in physically based Hillaire skies for Ray Tracing. Pick any custom .hdr or .exr tile below to light the map from an image."));
			if (pick >= 0 && pick < 3) c.act.Run("mirv_rt hdri %s", kRtHdriPresets[pick].token);
		}
		if (!rt.hdriProcedural && !rt.hdriPath.empty()) {
			Status(col, TF("Custom HDRI: {0}", FileBaseName(rt.hdriPath).c_str()), Acc().base);
		}
		RtWorldSkyboxLibraryRows(c, col);
	}

	if (Group(c, col, "config.look.rt.orient", T("Orientation & Tint"), true)) {
		RtWorldSkyOrientTintRows(c, col, rt.Active());
	}

	if (Group(c, col, "config.look.rt.clouds", T("Clouds"), true)) {
		if (rt.Active() && rt.HasFeat(R::kFeatSky)) {
			RtSkyRow(c, col, "rtskyclouds", "sky_clouds", rt.skyClouds,
				{ -1, TX("Cloud coverage"), 0.0f, 1.0f, 2, "", true, TX("How much of the sky the clouds cover.") });
			RtSkyRow(c, col, "rtskystorm", "sky_storm", rt.skyStorm,
				{ -1, TX("Storm darkness"), 0.0f, 1.0f, 2, "", true, TX("Darker, taller clouds that veil the sun.") });
			RtSkyRow(c, col, "rtskydensity", "sky_density", rt.skyDensity,
				{ -1, TX("Cloud thickness"), 0.2f, 2.0f, 2, "x", false, TX("How solid each cloud is.") });
			RtSkyRow(c, col, "rtskyheight", "sky_height", rt.skyHeight,
				{ -1, TX("Cloud height"), 500.0f, 4000.0f, 0, " m", false,
					TX("Height of the cloud base. Clouds always stay behind the map.") });
			RtSkyRow(c, col, "rtskywind", "sky_wind", rt.skyWind,
				{ -1, TX("Cloud speed"), 0.0f, 60.0f, 0, " m/s", true, TX("How fast the clouds drift.") });
			RtSkyRow(c, col, "rtskywinddir", "sky_wind_dir", rt.skyWindDir,
				{ -1, TX("Wind direction"), 0.0f, 360.0f, 0, kDeg, false, TX("Compass direction the clouds drift toward.") });
			RtSkyRow(c, col, "rtskywisps", "sky_wisps", rt.skyWisps,
				{ -1, TX("Wisps"), 0.0f, 1.0f, 2, "", true, TX("Thin, high streaks of cirrus.") });
			RtSkyRow(c, col, "rtskytrails", "sky_contrails", rt.skyContrails,
				{ -1, TX("Jet trails"), 0.0f, 1.0f, 2, "", true, TX("Contrails high across the sky.") });
			RtSkyRow(c, col, "rtskyhaze", "sky_haze", rt.skyHaze,
				{ -1, TX("Horizon haze"), 0.0f, 2.0f, 2, "", false, TX("Atmospheric aerosol turbidity toward the horizon.") });
			NoteRow(col, T("Procedural cloud and haze sliders apply to Golden, Storm and Overcast skies."), Ink::Soft);
		} else {
			RtWorldNativeCloudsRows(c, col);
		}
	}

	if (rt.Active() && rt.HasFeat(R::kFeatSky) && Group(c, col, "config.look.rt.night", T("Moon & stars"), true)) {
		RtSkyRow(c, col, "rtmoon", "moon", rt.moon,
			{ -1, TX("Moon brightness"), 0.0f, 4.0f, 2, "", true,
				TX("The moon lights the map once the sun is below the horizon. 0 hides it.") });
		RtSkyRow(c, col, "rtmoonphase", "moon_phase", rt.moonPhase,
			{ -1, TX("Moon phase"), 0.0f, 1.0f, 2, "", false,
				TX("0 new, 0.25 first quarter, 0.5 full, 0.75 last quarter.") });
		RtSkyRow(c, col, "rtmoonsize", "moon_size", rt.moonSize,
			{ -1, TX("Moon size"), 0.25f, 10.0f, 2, kDeg, false, TX("How large the moon looks. The real moon is 0.52.") });
		RtSkyRow(c, col, "rtstars", "stars", rt.stars,
			{ -1, TX("Stars"), 0.0f, 1.0f, 2, "", true, TX("Brightness of the stars at night.") });
		NoteRow(col, T("The moon rises as the sun sets. Choose night with Time of day under Sun."), Ink::Soft);
	}

	// Tab 3: Sun & Light (direct RT sun/GI/lamps controls when active — never waking legacy
	// Environment relight — and absorbed CS2 native Sun & Shadows when Ray Tracing is Off).
	if (Group(c, col, "config.look.rt.sun", T("Sun"), true)) {
		if (rt.Active() && (rt.HasFeat(R::kFeatDirectSun) || rt.HasFeat(R::kFeatSky))) {
			{
				const Def d = { -1, TX("Time of day"), 0.0f, 24.0f, 2, "", false,
					TX("Moves the sun and the moon. The sun rises at 6:00, is highest at noon and sets at 18:00; at night the moon lights the map."),
					Format::Clock };
				float v = 0.0f;
				if (ValueRow(col, "rttime", d, rt.timeOfDay, v))
					c.act.Run("mirv_rt time %s", NumQ(v, 2));
			}
			{
				const Def d = { -1, TX("Sun direction"), 0.0f, 360.0f, 0, kDeg, false,
					TX("Turns the sun\xE2\x80\x99s path: where it rises, stands at noon and sets. The moon follows it.") };
				float v = 0.0f;
				if (ValueRow(col, "rtsunpath", d, rt.sunPath, v))
					c.act.Run("mirv_rt sun_path %s", NumQ(v, 1));
			}
			{
				const Def d = { -1, TX("Sun brightness"), 0.0f, 8.0f, 2, "", false,
					TX("Intensity multiplier for the physical sun light.") };
				float v = 0.0f;
				if (ValueRow(col, "rtsunpower", d, rt.sunPower, v))
					c.act.Run("mirv_rt sun_power %s", NumQ(v, 2));
			}
			{
				const Def d = { -1, TX("Sun size"), 0.0f, 5.0f, 2, kDeg, false,
					TX("Angular diameter of the sun disc; larger softens ray-traced sun shadow penumbrae.") };
				float v = 0.0f;
				if (ValueRow(col, "rtsunangle", d, rt.sunAngle, v, rt.HasFeat(R::kFeatDirectSun)))
					c.act.Run("mirv_rt sun_angle %s", NumQ(v, 2));
			}
			{
				float rgb[3];
				if (Colour(col, "rtsuncolor", TX("Sun color"), rt.sunColor, 1.0f, rgb,
					TX("Tints the sunlight and sun disc. White keeps the natural physical color.")))
					c.act.Run("mirv_rt sun_color %s %s %s", NumQ(rgb[0], 3), NumQ(rgb[1], 3), NumQ(rgb[2], 3));
			}
			if (!rt.HasFeat(R::kFeatDirectSun)) {
				Status(col, T("Direct sun uses CS2 raster in this mode; sun direction still guides sky and GI."), Ink::Muted);
			}
		} else {
			RtWorldNativeSunRows(c, col);
		}
	}

	if (Group(c, col, "config.look.rt.lighting", T("Lighting & GI"), true)) {
		if (rt.Active()) {
			const bool directOn = rt.AnyFeat(R::kFeatDirectShadows);
			const bool giOn = rt.HasFeat(R::kFeatRtgi);
			{
				const Def d = { -1, TX("GI rays / pixel"), 1.0f, 4.0f, 0, "", false,
					TX("Interactive diffuse GI rays traced per half-res pixel. 2\xE2\x80\x93" "3 rays eliminate dark-room GI blotches at minimal cost.") };
				float v = 0.0f;
				if (ValueRow(col, "rtgispp", d, (float)rt.giSpp, v, giOn))
					c.act.Run("mirv_rt gi_spp %d", (int)std::lround(v));
			}
			{
				const Def d = { -1, TX("GI bounce intensity"), 0.0f, 4.0f, 2, "", true,
					TX("Strength of multi-bounce ray-traced global illumination off walls and floors.") };
				float v = 0.0f;
				if (ValueRow(col, "rtgibounce", d, rt.giBounce, v, giOn))
					c.act.Run("mirv_rt gi_bounce %s", NumQ(v, 2));
			}
			{
				const Def d = { -1, TX("Sky ambient"), 0.0f, 2.0f, 2, "", true,
					TX("Strength of indirect sky light arriving in outdoor and doorway shadows.") };
				float v = 0.0f;
				if (ValueRow(col, "rtgisky", d, rt.giSky, v, giOn))
					c.act.Run("mirv_rt gi_sky %s", NumQ(v, 2));
			}
			{
				const Def d = { -1, TX("Shadowed actor fill"), 0.0f, 2.0f, 2, "", false,
					TX("Subtle indirect wrap fill on players standing in deep backlit shade so gear stays readable.") };
				float v = 0.0f;
				if (ValueRow(col, "rtplayerfill", d, rt.playerFill, v, giOn || directOn))
					c.act.Run("mirv_rt player_fill %s", NumQ(v, 2));
			}
			SubHead(col, T("Map lamps & shadows"));
			{
				const Def d = { -1, TX("Map light power"), 0.0f, 8.0f, 2, "", false,
					TX("Brightness of the map\xE2\x80\x99s own lamps and interior lights.") };
				float v = 0.0f;
				if (ValueRow(col, "rtmaplights", d, rt.mapLightPower, v, directOn))
					c.act.Run("mirv_rt map_lights %s", NumQ(v, 2));
			}
			if (SwitchPress(col, "rtfilllights", TX("Fill lights"), rt.fillLights,
				TX("Map lights without a physical fixture that brighten dark spots."), directOn))
				c.act.Run("mirv_rt fill_lights %d", rt.fillLights ? 0 : 1);
			{
				const Def d = { -1, TX("Shadow softness"), 0.0f, 4.0f, 2, "\xC3\x97", false,
					TX("Scales sun and map-lamp shadow penumbra softness together.") };
				float v = 0.0f;
				if (ValueRow(col, "rtshadowsoft", d, rt.shadowSoftness, v, directOn))
					c.act.Run("mirv_rt shadow_softness %s", NumQ(v, 2));
			}
			{
				const Def d = { -1, TX("Lamp source angle"), 0.0f, 5.0f, 2, kDeg, false,
					TX("Effective radius of map lamps for soft area shadows.") };
				float v = 0.0f;
				if (ValueRow(col, "rtlampangle", d, rt.lampAngle, v, directOn))
					c.act.Run("mirv_rt lamp_angle %s", NumQ(v, 2));
			}
			if (!directOn) {
				Status(col, T("Direct lighting and shadows use CS2 raster in this mode."), Ink::Muted);
			}
		} else {
			NoteRow(col, T("Turn Ray Tracing on (Eevee, Hybrid or Full RT) to control ray-traced GI, map lamps and soft shadows."), Ink::Soft);
		}
	}

	// Tab 4: Exposure & Tone (RT filmic tone map + GPU auto-exposure when RT Filmic Post is on;
	// cleanly falls back to absorbed CS2 native Time of day / Exposure / Eye adaptation when off).
	if (Group(c, col, "config.look.rt.tone", T("Exposure & Tone"), true)) {
		const bool rtPostOn = rt.Active() && rt.HasFeat(R::kFeatPost);
		if (rtPostOn) {
			{
				const char* names[4];
				for (int i = 0; i < 4; ++i) names[i] = T(kRtTonemaps[i].label);
				const int sel = FindRtChoice(kRtTonemaps, rt.tonemap, 1);
				const int pick = CfgCam::OptionGrid(col, "rttonemap", T("Tone mapper"), names, 4, 2, sel, true, nullptr, 0,
					TX("AgX Punchy preserves highlight hue and crisp shadow contrast; AgX is softer; ACES is high-contrast filmic; PBR Neutral keeps raw linear colors."));
				if (pick >= 0 && pick < 4) c.act.Run("mirv_rt tonemap %s", kRtTonemaps[pick].token);
			}
			if (SwitchPress(col, "rtautoexp", TX("Auto exposure"), rt.autoExposure,
				TX("GPU luminance histogram eye adaptation running on the pre-tonemap HDR buffer."))) {
				if (rt.autoExposure) c.act.Run("mirv_rt exposure %s", NumQ(rt.exposureEv, 2));
				else c.act.Run("mirv_rt exposure auto");
			}
			{
				const Def d = { -1, rt.autoExposure ? TX("Exposure bias") : TX("Manual exposure"), -6.0f, 6.0f, 2, " EV", false,
					TX("Offsets the metered target brightness while Auto exposure is on, or pins manual exposure in stops while off.") };
				float v = 0.0f;
				if (ValueRow(col, "rtexpev", d, rt.exposureEv, v)) {
					if (rt.autoExposure) c.act.Run("mirv_rt exposure_bias %s", NumQ(v, 2));
					else c.act.Run("mirv_rt exposure %s", NumQ(v, 2));
				}
			}
		} else {
			if (rt.Active()) {
				NoteRow(col, T("Using CS2 native tone map and exposure. Enable RT Filmic Post & Tone Map on the Engine tab for AgX / ACES."), Ink::Soft);
			}
			RtWorldNativeExposureRows(c, col);
		}
	}
}

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
