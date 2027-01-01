// Config › Bots: record yourself in a private match, then have real bots perform it. Five cards, in the
// order a test goes: Takes (the state, the transport, one row per take, the selected take), Playback
// (loop, the path rule, the scene file, the demo pass), Actors and animations (the actor tools and the
// animation picker), Solid objects and Gun randomness. The list holds the cards; the inspector holds the
// selected card's groups (BotsCards.cpp, BotsPicker.cpp), and the head its Reset where a card has one.
//
// This replaces the BOTS tab of the Panorama Config panel (ConfigHudBotsTabJs.h,
// ConfigHudActorAnimPickerJs.h) with the same console lines. The Panorama tab was hidden outside a
// private match; this section stays and disables its controls there.

#include "BotsUi.h"

namespace Filmmaker {
namespace Ui {

namespace {

using namespace Bots;

struct CardInfo {
	const char* name;      // English; T() at draw
	ImU32 edge;
};

const CardInfo kCards[kCardCount] = {
	{ TX("Takes"), Ink::Danger },
	{ TX("Playback"), Edge::Rain },
	{ TX("Actors and animations"), Edge::View },
	{ TX("Solid objects"), Ink::Ok },
	{ TX("Gun randomness"), Edge::Recoil },
};

// The cards with a Reset, and whether it has anything to do. Takes and Actors have none.
bool HasReset(int card) { return card == kPlayback || card == kObjects || card == kGun; }

bool ResetEnabled(const BotsModel& m, int card) {
	if (!m.available) return false;
	switch (card) {
	case kPlayback: return m.loop || m.follow != "auto";
	case kObjects: return m.solidNew;
	case kGun: return m.noSpread || (int)std::lround(m.recoilRandom) != 100;
	default: return false;
	}
}

// The same lines the Panorama header chips ran. Playback's Reset never touches a take; Solid objects'
// leaves the props already placed as they are.
void ResetCard(PanelCtx& c, int card) {
	switch (card) {
	case kPlayback: c.act.Run("mirv_filmmaker takes loop off"); c.act.Run("mirv_filmmaker takes follow auto"); break;
	case kObjects: c.act.Run("mirv_filmmaker props solidnew off"); break;
	case kGun: c.act.Run("mirv_filmmaker takes nospread off"); c.act.Run("mirv_filmmaker takes recoilrandom 100"); break;
	default: break;
	}
}

std::string CardSummary(const BotsModel& m, int card) {
	switch (card) {
	case kTakes: return TakesCardSummary(m);
	case kPlayback: return PlaybackSummary(m);
	case kActors: return PickerSummary(m);
	case kObjects: return ObjectsSummary(m);
	default: return GunSummary(m);
	}
}

class ConfigBotsSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.bots"; }
	const char* Label() const override { return TX("Bots"); }
	Icon RailIcon() const override { return Icon::Bots; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const BotsModel& m = c.m.bots;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll + S(4.0f);
		const int sel = SelectedCard(c);
		for (int i = 0; i < kCardCount; ++i) {
			const std::string meta = CardSummary(m, i);
			ListRowSpec spec;
			spec.name = T(kCards[i].name);
			spec.meta = meta.c_str();
			spec.selected = i == sel;
			spec.marker = ListRowSpec::Marker::Square;
			// The Takes row carries the state: red while recording, green while a pass plays.
			spec.markerColor = (i == kTakes && m.available && Active(m)) ? StateTone(m) : kCards[i].edge;
			const float h = std::max(rowH, ListRowHeight(spec, area.W()));
			ImGui::PushID(i);
			if (ListRow("card", Rect(area.min.x, y, area.max.x, y + h), spec) && i != sel) SelectCard(c, i);
			ImGui::PopID();
			y += h;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const int card = SelectedCard(c);
		m_summary = CardSummary(c.m.bots, card);
		h.caption = T("Bots");
		h.title = T(kCards[card].name);
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override { return HasReset(SelectedCard(c)) ? ButtonWidth(T("Reset")) : 0.0f; }

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const int card = SelectedCard(c);
		if (!HasReset(card)) return;
		const float h = S(Surf().controlH), y = r.Center().y - h * 0.5f;
		const float rw = ButtonWidth(T("Reset"));
		if (Button("reset", Rect(r.max.x - rw, y, r.max.x, y + h), T("Reset"), ButtonKind::Quiet, ResetEnabled(c.m.bots, card)))
			ResetCard(c, card);
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		if (card < 0 || card >= kCardCount) return nullptr;
		return card == kObjects ? "Place props" : card == kGun ? "Gun randomness" : "";
	}

	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab takes[] = {
			{ TX("Takes"), "config.bots.takes.play config.bots.takes.list", "Record and play" },
			{ TX("Selected take"), "config.bots.takes.take config.bots.takes.direct" },
		};
		static const InspectorTab playback[] = {
			{ TX("Playback"), "config.bots.playback.rules" },
			{ TX("Scene file"), "config.bots.playback.file config.bots.playback.demo" },
		};
		static const InspectorTab actors[] = {
			{ TX("Animations"), "config.bots.anims.clip config.bots.anims.browse" },
			{ TX("Timing"), "config.bots.anims.timing" },
			{ TX("Actor tools"), "config.bots.actors.tools" },
		};
		switch (SelectedCard(c)) {
		case kTakes: out = takes; return 2;
		case kPlayback: out = playback; return 2;
		case kActors: out = actors; return 3;
		default: out = nullptr; return 0;
		}
	}

	void Inspector(PanelCtx& c, Column& col) override {
		switch (SelectedCard(c)) {
		case kTakes: TakesCard(c, col); break;
		case kPlayback: PlaybackCard(c, col); break;
		case kActors: ActorsCard(c, col); break;
		case kObjects: ObjectsCard(c, col); break;
		default: GunCard(c, col); break;
		}
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const BotsModel& m = c.m.bots;
		s.mode = T("Bots");
		s.badge = m.recording ? T("Recording") : (m.phase == "playing" ? T("Playing") : nullptr);
		// The headline does not wrap, so it takes the state's word; the sentence goes on the detail line.
		m_headline = m.available ? StateLabel(m) : std::string();
		s.headline = m_headline.c_str();
		s.headlineNote = nullptr;
		m_detail = m.available ? TakesSummary(m) + kDot + StatusSentence(m) : std::string(T("Bots need a private match. They can't join a demo."));
		if (!m.localAnim.empty()) m_detail += std::string(kDot) + TF("Playing: {0}", m.localAnim.c_str());
		s.detail = m_detail.c_str();
	}

	int Shortcuts(PanelCtx& c, const Shortcut*& out) override {
		if (!c.m.bots.available) {
			out = nullptr;
			return 0;
		}
		// The keys as the player has bound them.
		m_recordKey = c.m.bots.recordKey;
		m_playKey = c.m.bots.playKey;
		m_keys[0] = { { m_recordKey.c_str() }, 1, TX("Record") };
		m_keys[1] = { { m_playKey.c_str() }, 1, TX("Play") };
		out = m_keys;
		return 2;
	}

	// Esc steps back one layer: armed confirm -> animation search -> animation filters.
	bool Escape(PanelCtx& c) override {
		if (CancelPendingConfirm()) return true;
		if (SelectedCard(c) == kActors) {
			Picker& p = LocalPicker();
			if (p.query[0]) {
				p.query[0] = 0;
				p.top = 0;
				return true;
			}
			if (p.category >= 0 || p.source > 0) {
				p.category = -1;
				p.source = 0;
				p.top = 0;
				return true;
			}
		}
		return false;
	}

	void Leave(PanelCtx&) override { ClearTransientState(); }

private:
	std::string m_summary, m_headline, m_detail, m_recordKey, m_playKey;
	Shortcut m_keys[2] = {};
};

} // namespace

Section* MakeConfigBotsSection() {
	static ConfigBotsSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
