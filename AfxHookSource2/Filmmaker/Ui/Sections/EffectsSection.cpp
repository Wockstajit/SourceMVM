// Config › Effects: what CS2 already draws, changed. Three cards: Particle packs (the particle swaps by
// category, money on headshot, flash blindness, dynamic grenade lights), Atmosphere (smoke colour per
// team, the smoke's own look, the world tint) and World effects (Little Planet, Inception, Rolling
// Horizon, World Wave, World Fold). The list holds the cards, each with its switch when the card can be
// off; the inspector holds the selected card's groups (EffectsCards.cpp), and the head its Reset and
// switch. The tab footer (Keep between demos, RESET EFFECTS) closes the inspector.
//
// This replaces the EFFECTS tab of the Panorama Config panel (ConfigHudEffectsTabJs.h,
// ConfigHudAtmosphereTabJs.h, ConfigHudWorldWarpJs.h, ConfigHudEffectsResetJs.h) with the same controls
// and the same console lines. Sun, exposure, skybox, clouds and Event FX are on Config › Look.

#include "EffectsUi.h"

namespace Filmmaker {
namespace Ui {

namespace {

using namespace Fx;

enum Card { kParticles = 0, kAtmosphere, kWorldWarp, kCardCount };

struct CardInfo {
	const char* name;      // English; T() at draw
	ImU32 edge;
	const char* tip;       // the switch's tooltip, nullptr: the card has no switch
};

const CardInfo kCards[kCardCount] = {
	{ TX("Particle packs"), Edge::View, TX("Off keeps every effect at the CS2 default.") },
	{ TX("Atmosphere"), Edge::Bob, nullptr },
	{ TX("World effects"), Edge::Rain, TX("Bends the 3D world: Little Planet, Inception, Rolling Horizon, World Wave, and World Fold.") },
};

bool HasSwitch(int card) { return kCards[card].tip != nullptr; }

bool CardOn(const EffectsModel& m, int card) {
	switch (card) {
	case kParticles: return m.fxOn;
	case kWorldWarp: return m.warp.on;
	default: return false;
	}
}

bool CardActive(const EffectsModel& m, int card) {
	switch (card) {
	case kParticles: return m.fxOn || !m.flashBlind;
	case kAtmosphere: return !AtmosphereAtDefault(m);
	default: return m.warp.on;
	}
}

void ToggleCard(PanelCtx& c, int card) {
	if (card == kParticles) ToggleParticles(c);
	else if (card == kWorldWarp) ToggleWorldWarp(c);
}

bool ResetEnabled(const EffectsModel& m, int card) {
	switch (card) {
	case kParticles: return !ParticlesAtDefault(m);
	case kAtmosphere: return !AtmosphereAtDefault(m);
	default: return !WorldWarpAtDefault(m);
	}
}

void ResetCard(PanelCtx& c, int card) {
	switch (card) {
	case kParticles: ResetParticles(c); break;
	case kAtmosphere: ResetAtmosphere(c); break;
	default: ResetWorldWarp(c); break;
	}
}

std::string CardSummary(const EffectsModel& m, int card) {
	switch (card) {
	case kParticles: return ParticlesSummary(m);
	case kAtmosphere: return AtmosphereSummary(m);
	default: return WorldWarpSummary(m);
	}
}

class ConfigEffectsSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.effects"; }
	const char* Label() const override { return TX("Effects"); }
	Icon RailIcon() const override { return Icon::Effects; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const EffectsModel& m = c.m.effects;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll + S(4.0f);
		const int sel = Selected(c);
		for (int i = 0; i < kCardCount; ++i) {
			const std::string meta = CardSummary(m, i);
			bool on = CardOn(m, i);
			bool toggled = false;
			ListRowSpec spec;
			spec.name = T(kCards[i].name);
			spec.meta = meta.c_str();
			spec.selected = i == sel;
			spec.marker = ListRowSpec::Marker::Square;
			spec.markerColor = CardActive(m, i) ? kCards[i].edge : Fade(kCards[i].edge, 0.35f);
			spec.hasSwitch = HasSwitch(i);
			spec.switchOn = &on;
			spec.switchChanged = &toggled;
			const float h = std::max(rowH, ListRowHeight(spec, area.W()));
			ImGui::PushID(i);
			const bool clicked = ListRow("card", Rect(area.min.x, y, area.max.x, y + h), spec);
			ImGui::PopID();
			if (clicked && i != sel) {
				c.Value("config.effects.card", 0.0f) = (float)i;
				c.ui.Touch();
			}
			if (toggled) ToggleCard(c, i);
			y += h;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const int card = Selected(c);
		const EffectsModel& m = c.m.effects;
		const std::string note = CardSummary(m, card);
		m_summary = (HasSwitch(card) && CardOn(m, card)) ? std::string(T("On")) + kDot + note : note;
		h.caption = T("Effects");
		h.title = T(kCards[card].name);
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const int card = Selected(c);
		float w = ButtonWidth(T("Reset"));
		if (HasSwitch(card)) w += S(8.0f) + S(Metric::SwitchW) + S(6.0f);
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const int card = Selected(c);
		const float gap = S(8.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (HasSwitch(card)) {
			bool on = CardOn(c.m.effects, card);
			const float w = S(Metric::SwitchW) + S(6.0f);
			if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) ToggleCard(c, card);
			Tooltip(T(kCards[card].tip));
			x -= w + gap;
		}
		const float rw = ButtonWidth(T("Reset"));
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, ResetEnabled(c.m.effects, card)))
			ResetCard(c, card);
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		if (card < 0 || card >= kCardCount) return nullptr;
		return card == kWorldWarp ? "Little Planet;Inception" : "";
	}

	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab particles[] = {
			{ TX("Gunfire"), "config.effects.fx.gun config.effects.fx.damage", "Bullet tracers;Bullet impacts;Muzzle & shells;Money on headshot" },
			{ TX("Explosives"), "config.effects.fx.explosives", "Smoke;Flashbang;HE grenade;Molotov;Nade trails" },
			{ TX("Dynamic lights"), "config.effects.fx.lights" },
		};
		static const InspectorTab atmosphere[] = {
			{ TX("Smoke"), "config.effects.atmos.smoke" },
			{ TX("Look"), "config.effects.atmos.look" },
			{ TX("World tint"), "config.effects.atmos.tint" },
		};
		// World effects shows the settings of the effect that is picked, not all four.
		static const InspectorTab warp[][2] = {
			{ { TX("World preset"), "config.effects.ww.preset" }, { TX("Scene origin"), "config.effects.ww.origin" } },
			{ { TX("World preset"), "config.effects.ww.preset config.effects.ww.planet" }, { TX("Scene origin"), "config.effects.ww.origin" } },
			{ { TX("World preset"), "config.effects.ww.preset config.effects.ww.horizon" }, { TX("Scene origin"), "config.effects.ww.origin" } },
			{ { TX("World preset"), "config.effects.ww.preset config.effects.ww.wave" }, { TX("Scene origin"), "config.effects.ww.origin" } },
			{ { TX("World preset"), "config.effects.ww.preset config.effects.ww.fold" }, { TX("Scene origin"), "config.effects.ww.origin" } },
		};
		switch (Selected(c)) {
		case kParticles: out = particles; return 3;
		case kAtmosphere: out = atmosphere; return 3;
		default: out = warp[WarpSettings(c.m.effects)]; return 2;
		}
	}

	void Inspector(PanelCtx& c, Column& col) override {
		switch (Selected(c)) {
		case kParticles: ParticlesCard(c, col); break;
		case kAtmosphere: AtmosphereCard(c, col); break;
		default: WorldWarpCard(c, col); break;
		}
		Footer(c, col);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const EffectsModel& m = c.m.effects;
		s.mode = T("Effects");
		s.badge = nullptr;
		// Which cards are on, so the picture can be read against them.
		m_on.clear();
		for (int i = 0; i < kCardCount; ++i) {
			if (!HasSwitch(i) || !CardOn(m, i)) continue;
			if (!m_on.empty()) m_on += kDot;
			m_on += TF("{0} on", T(kCards[i].name));
		}
		s.headline = m_on.empty() ? T("Off") : m_on.c_str();
		s.headlineNote = nullptr;
		m_detail = (m.fxOn && !m.fxReady) ? std::string(T("Effects are still loading.")) : AtmosphereSummary(m);
		s.detail = m_detail.c_str();
	}

	bool Escape(PanelCtx&) override {
		if (m_confirmReset) { m_confirmReset = false; return true; }
		Session& s = Local();
		if (s.smokeOpen[0] || s.smokeOpen[1] || s.tintOpen) { CloseAllPickers(); return true; }
		return false;
	}

	void Leave(PanelCtx&) override {
		m_confirmReset = false;
		CloseAllPickers();
	}

private:
	static int Selected(PanelCtx& c) { return std::clamp((int)c.Value("config.effects.card", 0.0f), 0, kCardCount - 1); }

	// The tab footer: carry Look and Effects into the next demo, and put the whole tab back.
	void Footer(PanelCtx& c, Column& col) {
		const EffectsModel& m = c.m.effects;
		col.Gap(Metric::GroupGap);
		const Rect rule = col.Take(1.0f);
		ImGui::GetWindowDrawList()->AddLine(ImVec2(rule.min.x, rule.min.y), ImVec2(rule.max.x, rule.min.y), Surf().lineFaint, 1.0f);
		col.Gap(Metric::SpaceMd);
		bool keep = m.keepEffects;
		// "The next demo you load" only means something while a demo is loaded; a private match has none.
		if (!c.m.shell.Live()) {
			if (SwitchRow("keep", col, T("Keep between demos"), keep, nullptr, c.m.demo.loaded))
				c.act.Run("mirv_filmmaker effects keep effects %s", keep ? "on" : "off");
			Tooltip(TF("Carries {0} into the next demo you load. Off, each new demo starts from the defaults.", T("Look and Effects settings")));
		}
		const bool anyDirty = !ParticlesAtDefault(m) || !AtmosphereAtDefault(m) || !WorldWarpAtDefault(m);
		if (!anyDirty) m_confirmReset = false;
		if (ConfirmedButton(col, "reseteffects", m_confirmReset, T("Reset all effects"),
			T("Reset every effect setting?"), T("Reset all effects"), anyDirty)) {
			c.act.Run("mirv_filmmaker effects reset effects");
			c.act.Run("mirv_filmmaker worldwarp reset");
			Local().lastWarpMode = EffectsModel::WarpOff;
			CloseAllPickers();
		}
	}

	bool m_confirmReset = false;
	std::string m_summary, m_on, m_detail;
};

} // namespace

Section* MakeConfigEffectsSection() {
	static ConfigEffectsSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
