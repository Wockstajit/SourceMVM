// Config › Look: the look of the shot as nine consolidated cards. Presets first (the saved scenes
// and starting looks, which set every card under them), then Ray Tracing (the unified DXR 1.1
// engine, Eevee-vs-Cycles modes, per-feature passes, Sky & HDRI/skybox, Sun & Light, Exposure &
// Tone Map — absorbing the deprecated Sky, Lighting, Sun & exposure, and Skybox & clouds cards),
// Color & lens, Fog (height, volumetric & ground fog), Weather (all precipitation, rain renderer,
// wetness, puddles, wind debris, snow, sand & storm), Scene objects, Event FX, Round heat map, and
// Map. The tab footer (Keep between demos, RESET LOOK) closes the inspector.

#include "EffectsButtonRow.h"   // ConfirmRow
#include "LookScene.h"
#include "LookUi.h"

namespace Filmmaker {
namespace Ui {

namespace {

using namespace Look;

// LookScene.h's LookCard, as the plain ints the saved card index and the switches below use.
constexpr int kPresets = (int)LookCard::Presets, kRayTracing = (int)LookCard::RayTracing, kColor = (int)LookCard::Color,
	kFog = (int)LookCard::Fog, kWeather = (int)LookCard::Weather, kEventFx = (int)LookCard::EventFx,
	kCardCount = (int)LookCard::Count;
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
	{ TX("Ray Tracing"), Tone::Environment, false, LookSceneCard::Objects,
		TX("Switches the DXR 1.1 lighting, GI, sky and reflection renderer on or off, restoring CS2\xE2\x80\x99s native lighting.") },
	{ TX("Color & lens"), Tone::Environment, false, LookSceneCard::Objects, nullptr },
	{ TX("Fog"), Tone::Environment, false, LookSceneCard::Objects,
		TX("Turns height and RT volumetric fog off, and back on as it was. Ground fog has its own switch.") },
	{ TX("Weather"), Tone::Environment, false, LookSceneCard::Objects,
		TX("Switches weather, rain, wetness, puddles and wind debris off together, and puts them back.") },
	{ nullptr, Tone::Environment, true, LookSceneCard::Objects, nullptr },
	{ TX("Event FX"), Edge::Flare, false, LookSceneCard::Objects,
		TX("Spawns CS2 effects (explosions, fire, blood, sparks, fireworks) where a kill, a grenade, the bomb or a timeline marker happens.") },
	{ nullptr, Edge::Flare, true, LookSceneCard::HeatMap, nullptr },
	{ nullptr, Edge::View, true, LookSceneCard::Map, nullptr },
};

const char* CardName(int card) {
	return kCards[card].scene ? T(LookSceneCardTitle(kCards[card].sceneCard)) : T(kCards[card].name);
}

bool HasSwitch(const LookModel& m, int card) {
	if (card == kColor) return ColorCanToggle(m);
	return kCards[card].tip != nullptr;
}

bool CardOn(const LookModel& m, int card) {
	switch (card) {
	case kRayTracing: return m.rt.Active();
	case kColor: return ColorOn(m);
	case kFog: return PassOn(m, Pass::Fog);
	case kWeather: return WeatherOn(m);
	case kEventFx: return m.eventFx.on;
	default: return false;
	}
}

void ToggleCard(PanelCtx& c, int card) {
	switch (card) {
	case kRayTracing:
		if (c.m.look.rt.Active()) {
			const std::string& cur = c.m.look.rt.engine;
			if (!cur.empty() && cur != "off") Local().lastRtEngine = cur;
			c.act.Run("mirv_rt engine off");
		} else {
			const std::string& prev = Local().lastRtEngine;
			c.act.Run("mirv_rt engine %s", (!prev.empty() && prev != "off") ? prev.c_str() : "full");
		}
		break;
	case kColor: ColorToggle(c); break;
	case kFog: PassToggle(c, Pass::Fog); break;
	case kWeather: WeatherToggle(c); break;
	case kEventFx: c.act.Run("mirv_filmmaker eventfx toggle"); break;
	default: break;
	}
}

void ResetCard(PanelCtx& c, int card) {
	switch (card) {
	case kRayTracing: ResetRayTracing(c); break;
	case kColor: ResetLooks(c); break;
	case kFog: ResetFog(c); break;
	case kWeather: ResetWeather(c); break;
	case kEventFx: ResetEventFx(c); break;
	default: break;
	}
}

std::string CardSummary(PanelCtx& c, int card) {
	const LookModel& m = c.m.look;
	switch (card) {
	case kPresets: return PresetsSummary(m);
	case kRayTracing: return RayTracingSummary(m);
	case kColor: return LooksSummary(m);
	case kFog: return FogSummary(m);
	case kWeather: return WeatherSummary(m);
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

	float ListActionsWidth(PanelCtx& c) override {
		const LookModel& m = c.m.look;
		if (m.sceneOn) Local().envBypassed = false;
		if (!EnvBypassCanToggle(m)) return 0.0f;
		return ButtonWidth(Either(m.sceneOn, T("Environment on"), T("Original map")));
	}

	void ListActions(PanelCtx& c, const Rect& r) override {
		const LookModel& m = c.m.look;
		if (!EnvBypassCanToggle(m)) return;
		const char* label = m.sceneOn ? T("Environment on") : T("Original map");
		if (Button("envab", r, label, m.sceneOn ? ButtonKind::Toggled : ButtonKind::Quiet))
			EnvBypassToggle(c);
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll + S(4.0f);
		const int sel = Selected(c);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const float capH = S(20.0f);
		auto drawGroupHead = [&](const char* title) {
			y += S(10.0f);
			dl->AddLine(ImVec2(area.min.x + S(12.0f), y), ImVec2(area.max.x - S(12.0f), y), Surf().line, 1.0f);
			y += S(4.0f);
			const float th = TextSize(FontRole::Caption, "A").y;
			Caption(dl, ImVec2(area.min.x + S(12.0f), y + (capH - th) * 0.5f), Ink::Faint, title);
			y += capH;
		};
		for (int i = 0; i < kCardCount; ++i) {
			if (i == kFog) drawGroupHead(T("World"));
			else if (i == kEventFx) drawGroupHead(T("Effects"));
			const CardInfo& info = kCards[i];
			const std::string meta = CardSummary(c, i);
			bool on = false, has = false;
			if (info.scene) has = LookSceneCardSwitch(c, info.sceneCard, on);
			else if (HasSwitch(c.m.look, i)) { has = true; on = CardOn(c.m.look, i); }
			const bool was = on;
			bool toggled = false;
			ListRowSpec spec;
			spec.name = CardName(i);
			spec.meta = meta.c_str();
			spec.selected = i == sel;
			spec.marker = ListRowSpec::Marker::Square;
			spec.markerColor = (has && !on) ? Fade(info.edge, 0.30f) : info.edge;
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
				else ToggleCard(c, i);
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
		m_summary = (HasSwitch(m, card) && CardOn(m, card)) ? std::string(T("On")) + kDot + note : note;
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
		if (HasSwitch(c.m.look, card)) w += gap + S(Metric::SwitchW) + S(6.0f);
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const int card = Selected(c);
		if (kCards[card].scene) { LookSceneHeadActions(c, kCards[card].sceneCard, r); return; }
		if (card == kPresets) return;
		const float gap = S(8.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (HasSwitch(c.m.look, card)) {
			bool on = CardOn(c.m.look, card);
			const float w = S(Metric::SwitchW) + S(6.0f);
			if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) ToggleCard(c, card);
			if (kCards[card].tip) Tooltip(T(kCards[card].tip));
			x -= w + gap;
		}
		const float rw = ButtonWidth(T("Reset"));
		// Event FX's Reset is off while Event FX is; every other card's Reset always runs.
		const bool resetOk = card != kEventFx || c.m.look.eventFx.on;
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, resetOk)) {
			// Event FX's Reset removes the placed effects, so it asks first (at the top of the inspector).
			if (card == kEventFx && !c.m.look.eventFx.presets.empty()) Local().fxResetArmed = true;
			else ResetCard(c, card);
		}
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		if (card < 0 || card >= kCardCount) return nullptr;
		if (card == kRayTracing) return "Ray Tracing;Lighting;Sky;Sun;Skybox;HDRI;Eevee;Cycles;GI";
		if (card == kColor) return "Color;Contrast;Saturation;Bloom;Vignette;Film grain";
		if (card == kFog) return "Fog;Volumetric";
		if (card == kWeather) return "Weather;Rain;Wetness;Puddles;Debris";
		return "";
	}

	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab presets[] = {
			{ TX("Saved presets"), "config.look.presets.saved" },
			{ TX("Starting looks"), "config.look.presets.looks" },
		};
		static const InspectorTab raytracing[] = {
			{ TX("Engine"), "config.look.rt.engine", "Ray Tracing;Eevee;Cycles;GI;Reflections;Path-traced reflections;Shadows;Sharpness" },
			{ TX("Sky & HDRI"), "config.look.rt.skybox config.look.rt.orient config.look.rt.clouds config.look.rt.night", "Sky;Skybox;HDRI;Clouds;Moon;Stars" },
			{ TX("Sun & Light"), "config.look.rt.sun config.look.rt.lighting", "Sun;Lighting;Shadows" },
			{ TX("Exposure & Tone"), "config.look.rt.tone", "Exposure;Time of day;Tone map" },
		};
		static const InspectorTab color[] = {
			{ TX("Color"), "config.look.looks.color", "Contrast;Saturation" },
			{ TX("Lens"), "config.look.looks.lens", "Bloom;Vignette;Film grain" },
		};
		static const InspectorTab fog[] = {
			{ TX("Fog"), "config.look.fog.fog", "Volumetric" },
			{ TX("Ground fog"), "config.look.fog.ground" },
		};
		static const InspectorTab weather[] = {
			{ TX("General"), "config.look.wx.general", "Debris" },
			{ TX("Rain"), "config.look.wx.rain", "Wetness;Puddles" },
			{ TX("Snow"), "config.look.wx.snow" },
			{ TX("Sand"), "config.look.wx.sand" },
			{ TX("Storm"), "config.look.wx.storm" },
		};
		switch (Selected(c)) {
		case kPresets: out = presets; return 2;
		case kRayTracing: out = raytracing; return 4;
		case kColor: out = color; return 2;
		case kFog: out = fog; return 2;
		case kWeather: out = weather; return 5;
		default: out = nullptr; return 0;
		}
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const int card = Selected(c);
		Session& s = Local();
		if (card != kEventFx || c.m.look.eventFx.presets.empty()) s.fxResetArmed = false;
		if (s.fxResetArmed) {
			const int r = ConfirmRow(col, "fxreset", T("Remove all placed effects?"), T("Reset"));
			if (r == 1) ResetCard(c, card);
			if (r != 0) s.fxResetArmed = false;
		}
		switch (card) {
		case kPresets: PresetsCard(c, col); break;
		case kRayTracing: RayTracingCard(c, col); break;
		case kColor: ColorCard(c, col); break;
		case kFog: FogCard(c, col); break;
		case kWeather: WeatherCard(c, col); break;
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

	bool Escape(PanelCtx& c) override {
		Session& s = Local();
		if (s.resetArmed) { s.resetArmed = false; return true; }
		if (s.fxResetArmed) { s.fxResetArmed = false; return true; }
		if (s.eventFxDeleteArmed != 0) { s.eventFxDeleteArmed = 0; return true; }
		if (!s.deleteArmed.empty()) { s.deleteArmed.clear(); return true; }
		if (!s.skyPendingDelete.empty()) { s.skyPendingDelete.clear(); return true; }
		return LookSceneEscape(c);
	}

	void Leave(PanelCtx& c) override {
		Session& s = Local();
		s.resetArmed = false;
		s.fxResetArmed = false;
		s.eventFxDeleteArmed = 0;
		s.deleteArmed.clear();
		s.skyPendingDelete.clear();
		LookSceneLeave(c);
	}

private:
	static int Selected(PanelCtx& c) { return std::clamp((int)c.Value(kCardValue, 0.0f), 0, kCardCount - 1); }

	// The tab footer: carry Look and Effects into the next demo, and put the whole tab back. Separated
	// by >=2x whitespace and a quiet hairline so tab-global actions never visually blend into card controls.
	void Footer(PanelCtx& c, Column& col) {
		const LookModel& m = c.m.look;
		Session& s = Local();
		col.Gap(Metric::GroupGap);
		{
			const Rect hr = col.Take(Metric::SpaceXs);
			ImGui::GetWindowDrawList()->AddLine(ImVec2(hr.min.x, hr.Center().y), ImVec2(hr.max.x, hr.Center().y), Surf().line, 1.0f);
		}
		SubHead(col, T("Look"));
		bool keep = m.keepEffects;
		if (!c.m.shell.Live()) { // a private match loads no demo
			if (SwitchRow("keep", col, T("Keep between demos"), keep, nullptr))
				c.act.Run("mirv_filmmaker effects keep effects %s", keep ? "on" : "off");
			Tooltip(TF("Carries {0} into the next demo you load. Off, each new demo starts from the defaults.", T("Look and Effects settings")));
		}
		const int placed = m.objectCount + m.placedCount;
		const bool canReset = AnyLookModified(m);
		if (!s.resetArmed) {
			const Rect row = col.Row(Surf().controlH);
			const float gap = S(6.0f);
			const float rw = std::min(row.W(), ButtonWidth(T("Reset the whole look")));
			const float sw = ButtonWidth(T("Scene editor"));
			if (row.W() >= rw + sw + gap) {
				if (Button("openscene", Rect(row.min.x, row.min.y, row.min.x + sw, row.max.y), T("Scene editor"), ButtonKind::Quiet))
					NavigateTo(c, "config.scene");
				if (Button("resetlook", Rect(row.max.x - rw, row.min.y, row.max.x, row.max.y), T("Reset the whole look"),
					canReset ? ButtonKind::Danger : ButtonKind::Quiet)) {
					if (canReset) s.resetArmed = true;
					else ResetAll(c);
				}
			} else {
				if (Button("resetlook", Rect(row.max.x - rw, row.min.y, row.max.x, row.max.y), T("Reset the whole look"),
					canReset ? ButtonKind::Danger : ButtonKind::Quiet)) {
					if (canReset) s.resetArmed = true;
					else ResetAll(c);
				}
			}
		} else {
			NoteRow(col, T("Reset the look?"), Ink::Warn);
			if (placed > 0) {
				NoteRow(col, TN(placed,
					"This also removes your {0} scene object (CS2 assets, lights and meshes). Undo brings back the lights and meshes, not the CS2 assets.",
					"This also removes your {0} scene objects (CS2 assets, lights and meshes). Undo brings back the lights and meshes, not the CS2 assets."));
			}
			const char* labels[2] = { T("Reset everything"), T("Cancel") };
			const ButtonKind kinds[2] = { ButtonKind::DangerFill, ButtonKind::Quiet };
			const int hit = ButtonsRow("resetconfirm", col, nullptr, labels, kinds, 2);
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
