// Config › Ragdolls: how bodies die and lie. Five cards: Death animations (a baked death clip plays on
// the dying body before the ragdoll takes over), Nervous system (a shot body keeps reacting on the
// ground), Death weapon (the gun stays in the hand and can fire), Physics (the ragdoll convars) and
// Method acting (eye movement on living players). The list holds the cards, each with its master switch
// when it has one; the inspector holds the selected card's groups (RagdollsCards.cpp) and the tab footer
// (Keep between demos, RESET RAGDOLLS); the head holds the card's Reset and switch.
//
// The death animations card opens the per-player picker (RagdollsPicker.cpp). While it is open the list
// holds the clip library and the inspector the clip, the players and the filters: in Studio the clips
// fill the outliner beside the assign column, in Viewfinder they are the flyout beside the inspector
// card, so both layouts keep the Panorama picker's "browse on the left, assign on the right" split
// without a modal over the game. CLOSE in the head goes back to the cards.
//
// This replaces the RAGDOLLS tab of the Panorama Config panel (ConfigHudRagdollsTabJs.h,
// ConfigHudDeathAnimPickerJs.h) with the same controls and the same console lines.

#include "RagdollsUi.h"
#include "EffectsButtonRow.h"   // ConfirmedButton

namespace Filmmaker {
namespace Ui {

namespace {

using namespace Rag;

struct CardInfo {
	const char* name;      // English; T() at draw
	ImU32 edge;
	const char* reset;     // the header Reset's console line
	const char* toggle;    // the master switch's command base ("<base> on|off"), nullptr: none
	const char* tip;       // the switch's tooltip
};

const CardInfo kCards[kCardCount] = {
	{ TX("Death animations"), Edge::View, "mirv_filmmaker deathanim reset", "mirv_filmmaker deathanim",
		TX("Dying players play a death animation before they go limp. Nervous system needs this on.") },
	{ TX("Nervous system"), Edge::Bob, "mirv_filmmaker nervous reset", "mirv_filmmaker nervous",
		TX("Shot players keep moving on the ground for a few seconds: a hand goes to the wound, the chest heaves. "
		"Headshots go limp at once. Needs Death animations.") },
	{ TX("Death weapon"), Edge::Recoil, "mirv_filmmaker ragdollweapon reset", "mirv_filmmaker ragdollweapon keep",
		TX("Dead players hold on to their gun for a moment before it drops.") },
	{ TX("Physics"), Edge::Rain, "mirv_filmmaker ragdollphys reset", nullptr, nullptr },
	{ TX("Method acting"), Edge::Viewmodel, "mirv_filmmaker methodacting reset", "mirv_filmmaker methodacting",
		TX("Subtle eye movement and reactions. Works on agents with animated eyes.") },
};

bool CardOn(const M& m, int card) {
	switch (card) {
	case kDeathAnim: return m.daOn;
	case kNervous: return m.nsOn;
	case kWeapon: return m.weaponKeep;
	case kActing: return m.actingOn;
	default: return false;
	}
}

std::string CardSummary(const M& m, int card) {
	switch (card) {
	case kDeathAnim: return DeathAnimSummary(m);
	case kNervous: return NervousSummary(m);
	case kWeapon: return DeathWeaponSummary(m);
	case kPhysics: return PhysicsSummary(m);
	default: return ActingSummary(m);
	}
}

void ToggleCard(PanelCtx& c, int card) {
	if (kCards[card].toggle) c.act.Run("%s", Flip(kCards[card].toggle, CardOn(c.m.ragdolls, card)));
}

class ConfigRagdollsSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.ragdolls"; }
	const char* Label() const override { return TX("Ragdolls"); }
	Icon RailIcon() const override { return Icon::Ragdolls; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx& c) override {
		m_picker.Sync(c);
		return true;
	}

	const char* ListTitle(PanelCtx& c) override { return m_picker.IsOpen() ? m_picker.ListTitle(c) : T("RAGDOLLS"); }
	float ListActionsWidth(PanelCtx&) override { return m_picker.IsOpen() ? m_picker.ListActionsWidth() : 0.0f; }
	void ListActions(PanelCtx& c, const Rect& r) override {
		if (m_picker.IsOpen()) m_picker.ListActions(c, r);
	}

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		if (m_picker.IsOpen()) return m_picker.List(c, area, scroll);
		const M& m = c.m.ragdolls;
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
			spec.markerColor = kCards[i].edge;
			spec.hasSwitch = kCards[i].toggle != nullptr;
			spec.switchOn = &on;
			spec.switchChanged = &toggled;
			const float h = std::max(rowH, ListRowHeight(spec, area.W()));
			ImGui::PushID(i);
			const bool clicked = ListRow("card", Rect(area.min.x, y, area.max.x, y + h), spec);
			if (kCards[i].tip) Tooltip(T(kCards[i].tip));
			ImGui::PopID();
			if (clicked && i != sel) {
				c.Value("config.ragdolls.card", 0.0f) = (float)i;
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
		if (m_picker.IsOpen()) {
			m_picker.Head(c, h);
			return;
		}
		const M& m = c.m.ragdolls;
		const int card = Selected(c);
		const std::string note = CardSummary(m, card);
		m_summary = (kCards[card].toggle && CardOn(m, card)) ? std::string(T("On")) + kDot + note : note;
		h.caption = T("RAGDOLLS");
		h.title = T(kCards[card].name);
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		if (m_picker.IsOpen()) return m_picker.HeadActionsWidth();
		float w = ButtonWidth(T("Reset"));
		if (kCards[Selected(c)].toggle) w += S(8.0f) + S(Metric::SwitchW) + S(6.0f);
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		if (m_picker.IsOpen()) {
			m_picker.HeadActions(c, r);
			return;
		}
		const int card = Selected(c);
		const CardInfo& info = kCards[card];
		const float gap = S(8.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (info.toggle) {
			bool on = CardOn(c.m.ragdolls, card);
			const float w = S(Metric::SwitchW) + S(6.0f);
			if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) ToggleCard(c, card);
			Tooltip(T(info.tip));
			x -= w + gap;
		}
		// The Panorama header Reset was never disabled on these cards.
		const float rw = ButtonWidth(T("Reset"));
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet)) c.act.Run("%s", info.reset);
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		switch (card) {
		case kDeathAnim: return "Death animations";
		case kNervous: return "Reactions;Twitches;Writhing";
		case kWeapon: return "Death weapon";
		case kPhysics: return "Physics;Gravity";
		case kActing: return "Natural eye reactions";
		default: return nullptr;
		}
	}

	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab picker[] = {
			{ TX("Players"), "config.ragdolls.picker.assign" },
			{ TX("Hit area"), "config.ragdolls.picker.area" },
			{ TX("Filter"), "config.ragdolls.picker.filter" },
		};
		out = m_picker.IsOpen() ? picker : nullptr;
		return out ? 3 : 0;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		if (m_picker.IsOpen()) {
			m_picker.Inspector(c, col);
			return;
		}
		bool openPicker = false;
		switch (Selected(c)) {
		case kDeathAnim: DeathAnimCard(c, col, openPicker); break;
		case kNervous: NervousCard(c, col); break;
		case kWeapon: DeathWeaponCard(c, col); break;
		case kPhysics: PhysicsCard(c, col); break;
		default: ActingCard(c, col); break;
		}
		Footer(c, col);
		if (openPicker) m_picker.SetOpen(c, true);
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		if (m_picker.IsOpen()) {
			m_picker.Status(c, s);
			return;
		}
		const M& m = c.m.ragdolls;
		// Short lines: Viewfinder's status card is a fixed width and does not wrap. The death animation
		// source leads (what a death will play), the physics follow (how the body then lies).
		s.mode = T("RAGDOLLS");
		s.badge = nullptr;
		m_on = DeathAnimSummary(m);
		s.headline = m_on.c_str();
		s.headlineNote = nullptr;
		m_detail = PhysicsSummary(m);
		s.detail = m_detail.c_str();
	}

	// Esc steps back one layer: armed reset confirm -> picker search -> close picker.
	bool Escape(PanelCtx& c) override {
		if (m_confirmReset) {
			m_confirmReset = false;
			return true;
		}
		if (!m_picker.IsOpen()) return false;
		return m_picker.Escape(c);
	}

	void Leave(PanelCtx&) override { m_confirmReset = false; }

private:
	static int Selected(PanelCtx& c) { return std::clamp((int)c.Value("config.ragdolls.card", 0.0f), 0, kCardCount - 1); }

	// The tab footer: carry these settings into the next demo, and put all of them back.
	void Footer(PanelCtx& c, Column& col) {
		col.Gap(12.0f);
		bool keep = c.m.ragdolls.keepRagdolls;
		// "The next demo you load" only means something while a demo is loaded (Panorama hid it outside one).
		if (!c.m.shell.Live()) { // a private match loads no demo
			if (SwitchRow("keep", col, T("Keep between demos"), keep, nullptr, c.m.demo.loaded))
				c.act.Run("mirv_filmmaker effects keep ragdolls %s", keep ? "on" : "off");
			Tooltip(TF("Carries {0} into the next demo you load. Off, each new demo starts from the defaults.",
				T("the death animation, nervous system, death-weapon, physics and Method Acting settings")));
		}
		if (ConfirmedButton(col, "resetragdolls", m_confirmReset, T("Reset all ragdoll settings"),
			T("Reset every ragdoll setting?"), T("Reset all ragdoll settings")))
			c.act.Run("mirv_filmmaker effects reset ragdolls");
	}

	Picker m_picker;
	bool m_confirmReset = false;
	std::string m_summary, m_on, m_detail;
};

} // namespace

Section* MakeConfigRagdollsSection() {
	static ConfigRagdollsSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
