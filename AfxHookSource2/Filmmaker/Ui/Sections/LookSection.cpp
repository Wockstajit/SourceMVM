// Config › Look: the look of the shot as twelve cards. Presets first (the saved scenes and starting
// looks, which set every card under them), then the Environment's added renderer (Color & lens, Sky,
// Lighting, Fog, Weather), the scene (Scene objects, Event FX, Round heat map, Map) and CS2's own sun,
// exposure, skybox and clouds (Sun & exposure, Skybox & clouds). The list holds the cards in the
// Panorama LOOK tab's order, each with its switch when the card can be off; the inspector holds the
// selected card's groups (LookCards.cpp, LookWorld.cpp, LookEventFx.cpp), and the head its Reset and
// switch. The three scene cards are drawn by LookScene*.cpp behind LookScene.h. This replaces the LOOK
// tab of the Panorama Config panel (ConfigHudEnvironment*Js.h, ConfigHudClimateJs.h,
// ConfigHudLightingTabJs.h, ConfigHudWeatherSkyTabJs.h, ConfigHudEventFxJs.h) with the same controls
// and the same console lines. The tab footer (Keep between demos, RESET LOOK) closes the inspector.

#include "EffectsButtonRow.h"   // ConfirmRow
#include "LookScene.h"
#include "LookUi.h"

namespace Filmmaker {
namespace Ui {

namespace {

using namespace Look;

// LookScene.h's LookCard, as the plain ints the saved card index and the switches below use.
constexpr int kPresets = (int)LookCard::Presets, kColor = (int)LookCard::Color, kSky = (int)LookCard::Sky, kLighting = (int)LookCard::Lighting,
	kFog = (int)LookCard::Fog, kWeather = (int)LookCard::Weather, kSun = (int)LookCard::Sun,
	kSkybox = (int)LookCard::Skybox, kEventFx = (int)LookCard::EventFx, kCardCount = (int)LookCard::Count;
constexpr char kCardValue[] = "config.look.card";

struct CardInfo {
	const char* name;       // English; T() at draw (the scene cards name themselves)
	ImU32 edge;
	bool scene;             // drawn by LookScene*.cpp
	LookSceneCard sceneCard;
	const char* tip;        // the switch's tooltip, nullptr: the card has no switch
};

const CardInfo kCards[kCardCount] = {
	{ TX("Presets"), Tone::Environment, false, LookSceneCard::Objects, nullptr },
	{ TX("Color & lens"), Tone::Environment, false, LookSceneCard::Objects, nullptr },
	{ TX("Sky"), Tone::Environment, false, LookSceneCard::Objects,
		TX("Turns the added sky on or off, with its sun\xE2\x80\x99s light and shadows. Clouds and the Lighting card have their own switches.") },
	{ TX("Lighting"), Tone::Environment, false, LookSceneCard::Objects, nullptr },
	{ TX("Fog"), Tone::Environment, false, LookSceneCard::Objects,
		TX("Turns height fog off, and back on as it was. Ground fog has its own switch.") },
	{ TX("Weather"), Tone::Environment, false, LookSceneCard::Objects,
		TX("Switches the weather and its wet, snowy or sandy ground off together, and puts both back.") },
	{ nullptr, Tone::Environment, true, LookSceneCard::Objects, nullptr },
	{ TX("Sun & exposure"), Edge::View, false, LookSceneCard::Objects, nullptr },
	{ TX("Skybox & clouds"), Edge::View, false, LookSceneCard::Objects, nullptr },
	{ TX("Event FX"), Edge::Flare, false, LookSceneCard::Objects,
		TX("Spawns CS2 effects (explosions, fire, blood, sparks, fireworks) where a kill, a grenade, the bomb or a timeline marker happens.") },
	{ nullptr, Edge::Flare, true, LookSceneCard::HeatMap, nullptr },
	{ nullptr, Edge::View, true, LookSceneCard::Map, nullptr },
};

const char* CardName(int card) {
	return kCards[card].scene ? T(LookSceneCardTitle(kCards[card].sceneCard)) : T(kCards[card].name);
}

bool HasSwitch(int card) { return kCards[card].tip != nullptr; }

bool CardOn(const LookModel& m, int card) {
	switch (card) {
	case kSky: return PassOn(m, Pass::Sky);
	case kFog: return PassOn(m, Pass::Fog);
	case kWeather: return WeatherOn(m);
	case kEventFx: return m.eventFx.on;
	default: return false;
	}
}

void ToggleCard(PanelCtx& c, int card) {
	switch (card) {
	case kSky: PassToggle(c, Pass::Sky); break;
	case kFog: PassToggle(c, Pass::Fog); break;
	case kWeather: WeatherToggle(c); break;
	case kEventFx: c.act.Run("mirv_filmmaker eventfx toggle"); break;
	default: break;
	}
}

void ResetCard(PanelCtx& c, int card) {
	switch (card) {
	case kColor: ResetLooks(c); break;
	case kSky: ResetSky(c); break;
	case kLighting: ResetLighting(c); break;
	case kFog: ResetFog(c); break;
	case kWeather: ResetWeather(c); break;
	case kSun: ResetSunExposure(c); break;
	case kSkybox: ResetSkyboxClouds(c); break;
	case kEventFx: ResetEventFx(c); break;
	default: break;
	}
}

std::string CardSummary(PanelCtx& c, int card) {
	const LookModel& m = c.m.look;
	switch (card) {
	case kPresets: return PresetsSummary(m);
	case kColor: return LooksSummary(m);
	case kSky: return SkySummary(m);
	case kLighting: return LightingSummary(m);
	case kFog: return FogSummary(m);
	case kWeather: return WeatherSummary(m);
	case kSun: return SunSummary(m);
	case kSkybox: return SkyboxSummary(m);
	case kEventFx: return EventFxSummary(m);
	default: return LookSceneCardSummary(c, kCards[card].sceneCard);
	}
}

class ConfigLookSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.look"; }
	const char* Label() const override { return TX("Look"); }
	Icon RailIcon() const override { return Icon::Look; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll + S(4.0f);
		const int sel = Selected(c);
		for (int i = 0; i < kCardCount; ++i) {
			const CardInfo& info = kCards[i];
			const std::string meta = CardSummary(c, i);
			bool on = false, has = false;
			if (info.scene) has = LookSceneCardSwitch(c, info.sceneCard, on);
			else if (HasSwitch(i)) { has = true; on = CardOn(c.m.look, i); }
			const bool was = on;
			bool toggled = false;
			ListRowSpec spec;
			spec.name = CardName(i);
			spec.meta = meta.c_str();
			spec.selected = i == sel;
			spec.marker = ListRowSpec::Marker::Square;
			spec.markerColor = info.edge;
			spec.hasSwitch = has;
			spec.switchOn = &on;
			spec.switchChanged = &toggled;
			const float h = std::max(rowH, ListRowHeight(spec, area.W()));
			ImGui::PushID(i);
			const bool clicked = ListRow("card", Rect(area.min.x, y, area.max.x, y + h), spec);
			ImGui::PopID();
			if (clicked && i != sel) {
				c.Value(kCardValue, 0.0f) = (float)i;
				c.ui.Touch();
			}
			if (toggled) {
				if (info.scene) LookSceneCardSetOn(c, info.sceneCard, !was);
				else {
					ToggleCard(c, i);
					// The Sky asks first: show its notice where it is read.
					if (i == kSky && Local().skyWarnOpen && i != sel) {
						c.Value(kCardValue, 0.0f) = (float)i;
						c.ui.Touch();
					}
				}
			}
			y += h;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const int card = Selected(c);
		if (kCards[card].scene) { LookSceneHead(c, kCards[card].sceneCard, h); return; }
		const LookModel& m = c.m.look;
		m_caption = T("Look");
		const std::string note = CardSummary(c, card);
		m_summary = (HasSwitch(card) && CardOn(m, card)) ? std::string(T("On")) + kDot + note : note;
		h.caption = m_caption.c_str();
		h.title = CardName(card);
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const int card = Selected(c);
		if (kCards[card].scene) return LookSceneHeadActionsWidth(c, kCards[card].sceneCard);
		if (card == kPresets) return 0.0f; // nothing to reset: the card lists files
		const float gap = S(8.0f);
		float w = ButtonWidth(T("Reset"));
		if (HasSwitch(card)) w += gap + S(Metric::SwitchW) + S(6.0f);
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const int card = Selected(c);
		if (kCards[card].scene) { LookSceneHeadActions(c, kCards[card].sceneCard, r); return; }
		if (card == kPresets) return;
		const float gap = S(8.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (HasSwitch(card)) {
			bool on = CardOn(c.m.look, card);
			const float w = S(Metric::SwitchW) + S(6.0f);
			if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) ToggleCard(c, card);
			Tooltip(T(kCards[card].tip));
			x -= w + gap;
		}
		const float rw = ButtonWidth(T("Reset"));
		// Event FX's Reset is off while Event FX is; every other card's Reset always runs.
		const bool resetOk = card != kEventFx || c.m.look.eventFx.on;
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, resetOk)) {
			// Event FX's Reset removes the placed effects, so it asks first (at the top of the inspector).
			if (card == kEventFx && !c.m.look.eventFx.presets.empty()) c.Flag("config.look.confirmfx", false) = true;
			else ResetCard(c, card);
		}
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		if (card < 0 || card >= kCardCount) return nullptr;
		return card == kLighting ? "Lighting" : card == kWeather ? "Weather" : "";
	}

	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab presets[] = {
			{ TX("Saved presets"), "config.look.presets.saved" },
			{ TX("Starting looks"), "config.look.presets.looks" },
		};
		static const InspectorTab color[] = {
			{ TX("Color"), "config.look.looks.color", "Contrast;Saturation" },
			{ TX("Lens"), "config.look.looks.lens", "Bloom;Vignette;Film grain" },
		};
		static const InspectorTab sky[] = {
			{ TX("Sun & sky"), "config.look.sky.sun" },
			{ TX("Moon"), "config.look.sky.moon" },
			{ TX("Clouds"), "config.look.sky.clouds" },
		};
		static const InspectorTab light[] = {
			{ TX("Light"), "config.look.light.light" },
			{ TX("Shadows"), "config.look.light.shadows" },
			{ TX("Exposure"), "config.look.light.exposure" },
		};
		static const InspectorTab fog[] = {
			{ TX("Fog"), "config.look.fog.fog" },
			{ TX("Ground fog"), "config.look.fog.ground" },
		};
		static const InspectorTab weather[] = {
			{ TX("General"), "config.look.wx.general" },
			{ TX("Rain"), "config.look.wx.rain" },
			{ TX("Snow"), "config.look.wx.snow" },
			{ TX("Sand"), "config.look.wx.sand" },
			{ TX("Storm"), "config.look.wx.storm" },
		};
		static const InspectorTab sun[] = {
			{ TX("Time of day"), "config.look.sun.tod" },
			{ TX("Sun"), "config.look.sun.sun" },
		};
		static const InspectorTab skybox[] = {
			{ TX("Skybox"), "config.look.skybox.skybox" },
			{ TX("Orientation"), "config.look.skybox.orient" },
			{ TX("Clouds"), "config.look.skybox.clouds" },
		};
		switch (Selected(c)) {
		case kPresets: out = presets; return 2;
		case kColor: out = color; return 2;
		case kSky: out = sky; return 3;
		case kLighting: out = light; return 3;
		case kFog: out = fog; return 2;
		case kWeather: out = weather; return 5;
		case kSun: out = sun; return 2;
		case kSkybox: out = skybox; return 3;
		default: out = nullptr; return 0;
		}
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const int card = Selected(c);
		bool& fxReset = c.Flag("config.look.confirmfx", false);
		if (card != kEventFx || c.m.look.eventFx.presets.empty()) fxReset = false;
		if (fxReset) {
			const int r = ConfirmRow(col, "fxreset", T("Remove all placed effects?"), T("Reset"));
			if (r == 1) ResetCard(c, card);
			if (r != 0) fxReset = false;
		}
		switch (card) {
		case kPresets: PresetsCard(c, col); break;
		case kColor: ColorCard(c, col); break;
		case kSky: SkyCard(c, col); break;
		case kLighting: LightingCard(c, col); break;
		case kFog: FogCard(c, col); break;
		case kWeather: WeatherCard(c, col); break;
		case kSun: SunExposureCard(c, col); break;
		case kSkybox: SkyboxCloudsCard(c, col); break;
		case kEventFx: EventFxCard(c, col); break;
		default: LookSceneInspector(c, kCards[card].sceneCard, col); break;
		}
		Footer(c, col);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const int card = Selected(c);
		if (kCards[card].scene) { LookSceneStatus(c, kCards[card].sceneCard, s); return; }
		const LookModel& m = c.m.look;
		s.mode = T("Look");
		s.badge = m.prepBusy ? T("Preparing") : nullptr;
		m_headline = m.presetSaved.empty() ? T("Unsaved scene") : m.presetSaved;
		s.headline = m_headline.c_str();
		s.headlineNote = m.presetDirty ? T("modified") : nullptr;
		m_detail = m.prepBusy ? (m.prepText.empty() ? std::string(T("Preparing the map")) : m.prepText)
			: (!m.message.empty() ? m.message : CardSummary(c, card));
		s.detail = m_detail.c_str();
	}

	int Shortcuts(PanelCtx& c, const Shortcut*& out) override {
		const int card = Selected(c);
		if (kCards[card].scene) return LookSceneShortcuts(c, kCards[card].sceneCard, out);
		out = nullptr;
		return 0;
	}

	void Overlay(PanelCtx& c, const Rect& game) override { LookSceneOverlay(c, game); }
	bool Escape(PanelCtx& c) override { return LookSceneEscape(c); }
	void Leave(PanelCtx& c) override { LookSceneLeave(c); }

private:
	static int Selected(PanelCtx& c) { return std::clamp((int)c.Value(kCardValue, 0.0f), 0, kCardCount - 1); }

	// The tab footer: carry Look and Effects into the next demo, and put the whole tab back. Then the
	// stateful lines (the map cache being prepared, the scene's preset, the backend's last message).
	void Footer(PanelCtx& c, Column& col) {
		const LookModel& m = c.m.look;
		Session& s = Local();
		col.Gap(12.0f);
		bool keep = m.keepEffects;
		if (!c.m.shell.Live()) { // a private match loads no demo
			if (SwitchRow("keep", col, T("Keep between demos"), keep, nullptr))
				c.act.Run("mirv_filmmaker effects keep effects %s", keep ? "on" : "off");
			Tooltip(TF("Carries {0} into the next demo you load. Off, each new demo starts from the defaults.", T("Look and Effects settings")));
		}
		const Rect row = col.Row(Surf().controlH);
		const int placed = m.objectCount + m.placedCount;
		if (Button("resetlook", row, T("Reset the whole look"), ButtonKind::Danger)) {
			// A reset that would also take away the objects placed asks first.
			if (placed > 0) s.resetArmed = true;   // only "Reset everything" below confirms
			else ResetAll(c);
		}
		if (s.resetArmed) {
			if (placed <= 0) s.resetArmed = false;
			NoteRow(col, T("Reset the look?"), Ink::Warn);
			NoteRow(col, TN(placed,
				"This also removes your {0} scene object (CS2 assets, lights and meshes). Undo brings back the lights and meshes, not the CS2 assets.",
				"This also removes your {0} scene objects (CS2 assets, lights and meshes). Undo brings back the lights and meshes, not the CS2 assets."));
			const char* labels[2] = { T("Reset everything"), T("Cancel") };
			const int hit = ButtonRow(col, "resetconfirm", nullptr, labels, 2);
			if (hit == 0) ResetAll(c);
			else if (hit == 1) s.resetArmed = false;
		}
		// The stateful lines, last, so one that comes or goes moves nothing above it.
		if (m.prepBusy)
			Look::Status(col, m.prepText.empty() ? T("Preparing the map") : m.prepText.c_str(), Ink::Warn);
		if (m.sceneOn) {
			std::string line;
			if (!m.sceneMap.empty() && m.sceneMap != m.envMap) line = std::string(TF("Waiting for map {0}", m.sceneMap.c_str())) + kDot;
			// Named, so the line under RESET LOOK does not read as a stray word.
			line += std::string(T("Scene preset")) + kDot + (m.presetSaved.empty() ? T("Unsaved scene") : m.presetSaved.c_str());
			if (m.presetDirty) line += std::string(kDot) + T("modified");
			Look::Status(col, line.c_str());
		}
		if (!m.message.empty()) Look::Status(col, m.message.c_str(), Edge::Recoil);
	}

	std::string m_caption, m_summary, m_headline, m_detail;
};

} // namespace

void OpenLookCard(PanelCtx& c, LookCard card) {
	c.ui.workspace = Workspace::Config;
	c.ui.section[(int)Workspace::Config] = "config.look";
	c.Value(kCardValue, 0.0f) = (float)(int)card;
	c.ui.Touch();
}

Section* MakeConfigLookSection() {
	static ConfigLookSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
