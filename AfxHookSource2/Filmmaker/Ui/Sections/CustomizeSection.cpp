// Camera › Customize player: re-skin a player of the demo (agent, primary, secondary, knife, gloves).
//
// One flow, top to bottom: pick a player in the list, read their loadout, pick a slot, pick a finish,
// set its wear, Apply.
//
//   list       every T and CT player of the demo by side, alive or dead, with who CS2 is watching,
//              who is dead, which are bots and whose loadout this section changed. A pick is
//              `mirv_filmmaker cosmetics pick <controller>`: the player becomes the target and the view
//              goes to first person on them (CS2's spectate, or the free cam at a dead player's eyes).
//   head       the target and their side; View player points the camera at them again.
//   inspector  Loadout (the five slots; the selected one is what the picker edits), the picker for that
//              slot (search, filter, list), its wear, and the apply bar. All players holds the agent
//              actions that change every player at once.
//
// The Panorama modal's 3D preview and item thumbnails are not recreated: the game picture stays
// visible beside the inspector, and the target in it shows the result once Apply sent the picks.
//
// Engine-free.

#include "CustomizeUi.h"
#include "EffectsButtonRow.h"

#include <imgui.h>

#include <algorithm>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

using namespace Cust;

const char* TeamWord(int team) {
	return team == 3 ? T("Counter-Terrorist") : (team == 2 ? T("Terrorist") : T("Spectated player"));
}

const char* SideCaption(int team) {
	return team == 3 ? T("Counter-Terrorists") : (team == 2 ? T("Terrorists") : T("Other players"));
}

// One instance in Camera and one in Config (the owner asked for it in both, at the bottom of the rail);
// each takes its workspace's accent from the shell like every other section.
class CustomizeSection final : public Section {
public:
	CustomizeSection(Workspace space, const char* key) : m_space(space), m_key(key) {}
	Workspace Space() const override { return m_space; }
	const char* Key() const override { return m_key; }
	const char* Label() const override { return TX("Customize player"); }
	Icon RailIcon() const override { return Icon::Player; }
	bool RailBottom() const override { return true; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }
	const char* ListTitle(PanelCtx&) override { return T("Players"); }
	const char* ListNote(PanelCtx& c) override { return Fmt("%d", (int)c.m.customize.players.size()); }

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		State& st = SharedState();
		Sync(c, st);
		const CM& m = c.m.customize;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll;
		if (m.players.empty()) {
			Column col(Rect(area.min.x, y, area.max.x, area.max.y + scroll), 0.0f);
			col.Gap(8.0f);
			NoteRow(col, T("Players appear here once the demo is playing."));
			return col.Used() + S(8.0f);
		}
		ImDrawList* dl = ImGui::GetWindowDrawList();
		int lastTeam = -1;
		for (size_t i = 0; i < m.players.size(); ++i) {
			const CM::Player& p = m.players[i];
			// A caption where the side changes (the roster is T first, then CT): the side and its count.
			if (p.team != lastTeam) {
				lastTeam = p.team;
				int count = 0;
				for (const CM::Player& q : m.players) count += q.team == p.team ? 1 : 0;
				const float capH = S(lastTeam == m.players.front().team ? 28.0f : 36.0f);
				const char* cap = SideCaption(p.team);
				const float cy = y + capH - S(10.0f) - TextSize(FontRole::Caption, "A").y;
				const float x = area.min.x + S(Metric::PadX);
				Caption(dl, ImVec2(x, cy), Tone::Team(p.team), cap);
				TextIn(dl, FontRole::NumSmall, Rect(x + CaptionWidth(cap) + S(8.0f), cy, area.max.x, cy + TextSize(FontRole::Caption, "A").y),
					Ink::Faint, Fmt("%d", count), 0.0f);
				y += capH;
			}
			// The second line says only what sets the player apart: watched, dead, a bot, changed here.
			std::string meta;
			auto add = [&](const char* word) { meta += (meta.empty() ? "" : " \xC2\xB7 ") + std::string(word); };
			if (p.controller == m.spectated && p.alive) add(T("Watching"));
			if (!p.alive) add(T("Dead"));
			if (IsBot(&p)) add(T("Bot"));
			if (st.edited.count(p.key)) add(T("Changed"));
			ListRowSpec spec;
			spec.name = p.name.c_str();
			spec.meta = meta.empty() ? nullptr : meta.c_str();
			spec.selected = p.controller == m.target;
			spec.marker = ListRowSpec::Marker::Dot;
			spec.markerColor = p.alive ? Tone::Team(p.team) : Fade(Tone::Team(p.team), 0.4f);
			ImGui::PushID((int)i);
			if (ListRow("player", Rect(area.min.x, y, area.max.x, y + rowH), spec))
				c.act.Run("mirv_filmmaker cosmetics pick %d", p.controller);
			if (!p.alive) Tooltip(T("Dead. Picking them shows the view from where they died."));
			else if (IsBot(&p)) Tooltip(T("A bot. Its loadout can\xE2\x80\x99t be changed, only its agent (All players)."));
			ImGui::PopID();
			y += rowH;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		State& st = SharedState();
		Sync(c, st);
		const CM& m = c.m.customize;
		const CM::Player* p = m.Target();
		h.caption = T("Customize player");
		h.title = p ? Own(m_title, p->name) : T("No player picked");
		h.titleNote = (p && !p->alive) ? Fmt("\xC2\xB7 %s", T("Dead")) : nullptr;
		if (p) {
			std::string summary = TeamWord(p->team);
			if (IsBot(p)) summary += std::string(" \xC2\xB7 ") + T("Bot");
			h.summary = Own(m_summary, summary);
		} else {
			h.summary = nullptr;
		}
	}

	float HeadActionsWidth(PanelCtx&) override { return S(28.0f * 2.0f + 4.0f); }
	void HeadActions(PanelCtx& c, const Rect& r) override {
		State& st = SharedState();
		const CM& m = c.m.customize;
		const float w = S(28.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		// Reset to demo: was a full-width bar under the wear; asks first in the slim bar there.
		const CM::Player* p = m.Target();
		const bool canReset = p && CanEdit(m) && !IsBot(p);
		const float rx = r.max.x - w * 2.0f - S(4.0f);
		if (IconButton("reset", Rect(rx, y, rx + w, y + h), Icon::Undo, ButtonKind::Plain, canReset,
				T("Reset to demo: remove every finish, knife, glove and agent change for this player")))
			st.confirmReset = true;
		// The pick again: back to first person on the target after the camera moved away.
		if (IconButton("view", Rect(r.max.x - w, y, r.max.x, y + h), Icon::Eye, ButtonKind::Plain, m.Target() != nullptr, T("View player")))
			c.act.Run("mirv_filmmaker cosmetics pick %d", m.target);
	}

	// ------------------------------------------------------------------------------------- inspector
	int Tabs(PanelCtx&, const InspectorTab*& out) override {
		static const InspectorTab tabs[] = {
			{ TX("Loadout"), "camera.customize.loadout camera.customize.picker", "Agents;Knife;Gloves;skins;OG viewmodel" },
			{ TX("All players"), "camera.customize.agents" },
		};
		out = tabs;
		return 2;
	}

	void Inspector(PanelCtx& c, Column& col) override {
		State& st = SharedState();
		Sync(c, st);
		const CM& m = c.m.customize;
		const CM::Player* p = m.Target();
		const bool vf = CurrentScope().layout == Layout::Viewfinder;
		bool fitList = false;
		if (!p) {
			col.Gap(4.0f);
			if (m.players.empty()) {
				EmptyState("noplayers", col, Icon::Player,
					c.m.demo.loaded ? T("No player picked") : T("No demo loaded"),
					T("Players appear here once the demo is playing."));
			} else {
				NoteRow(col, T("Pick a player from the list. Their loadout shows here, and you can change any slot of it."), Ink::Body);
			}
		} else {
			const int pending = PendingCount(st);
			const char* summary = pending ? TN(pending, "{0} change not applied", "{0} changes not applied") : nullptr;
			if (Group(c, col, "camera.customize.loadout", T("Loadout"), true, summary)) LoadoutRows(c, col, st);
			if (IsBot(p)) {
				col.Gap(6.0f);
				NoticeBanner("botnote", col, NoticeTone::Info,
					T("A bot\xE2\x80\x99s loadout can\xE2\x80\x99t be changed. The All players tab still changes its agent."));
			} else {
				const int slot = ActiveSlot(c);
				const CM::Item* it = Selected(m, st, slot);
				const SlotState& ss = st.slot[slot];
				std::string pickerSummary = it ? it->name : std::string();
				if (ss.query[0] || (!Grouped(slot) && ss.rarity != 0)) {
					pickerSummary = pickerSummary.empty()
						? std::string(Fmt("%d / %d", st.lastMatchCount, (int)ss.opts.size()))
						: pickerSummary + " \xC2\xB7 " + Fmt("%d / %d", st.lastMatchCount, (int)ss.opts.size());
				}
				if (Group(c, col, "camera.customize.picker", PickerTitle(c, st), true,
						pickerSummary.empty() ? nullptr : pickerSummary.c_str())) {
					PickerControls(c, col, st);
					// The list takes the room the rest leaves, so the wear and the apply bar stay in view.
					// Studio's inspector has a set height; Viewfinder's card grows to its content, so there the
					// room is what a card under the command bar and over the timeline gets.
					const float below = WearBlockHeight(c, st, col.Right() - col.Left()) + kApplyBarH + 12.0f;
					const float body = vf ? ImGui::GetIO().DisplaySize.y / Scale() - 470.0f : col.Area().H() / Scale();
					const float room = body - col.Used() / Scale() - below + (vf ? 0.0f : m_fit);
					const float listH = std::clamp(room, 4.0f * 32.0f + 8.0f, 22.0f * 32.0f);
					FinishList(c, col, st, listH);
					WearBlock(c, col, st);
					fitList = !vf;
				}
				ApplyBar(c, col, st);
			}
		}

		// For every player at once: these write straight away, like Reset (no staging for ten players).
		if (Group(c, col, "camera.customize.agents", T("All players"), false, T("Agents"))) {
			NoteRow(col, T("These change every player right away, bots included."));
			const char* labels[2] = { T("Randomize agents"), T("Apply agent to all players") };
			const char* tips[2] = { T("Give every player a different agent from their own team."),
				T("Put the selected agent on every player of the matching team.") };
			const bool enabled[2] = { !m.catalog[CM::Agent].empty(), p != nullptr };
			// Ten players change at once, so both ask first. confirmAgents is transient (never persisted).
			if (st.confirmAgents >= 0 && !enabled[st.confirmAgents >= 1 ? 1 : 0]) st.confirmAgents = -1;
			if (st.confirmAgents >= 0) {
				const int which = st.confirmAgents >= 1 ? 1 : 0;
				const int r = ConfirmRow(col, "agentsconfirm", T("Change the agent on every player?"), labels[which]);
				if (r == 1) {
					if (which == 0) RandomizeAgents(c);
					else AgentToAll(c, st);
				}
				if (r != 0) st.confirmAgents = -1;
			} else {
				const int b = FitButtonRow(col, "agents", nullptr, labels, 2, nullptr, enabled, tips);
				if (b >= 0) st.confirmAgents = b;
			}
		}

		// The estimate of what follows the list is close, not exact (wrapped text, a translation): what
		// the inspector over- or undershot by trims or grows the list next frame. Do not wind m_fit up on
		// short lists (e.g. 2 Default knives) that intentionally shrink to their content.
		if (fitList) {
			const float slack = (col.Area().H() - col.Used()) / Scale() - 12.0f;
			if (slack < 0.0f || st.lastMatchCount > 3)
				m_fit = std::clamp(m_fit + slack, -160.0f, 160.0f);
			else
				m_fit = 0.0f;
		}
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		State& st = SharedState();
		Sync(c, st);
		const CM& m = c.m.customize;
		const CM::Player* p = m.Target();
		s.mode = T("Customize player");
		s.badge = (p && st.dirty) ? T("Not applied") : ((p && !p->alive) ? T("Dead") : nullptr);
		s.headline = p ? Own(m_title, p->name) : T("No player picked");
		s.headlineNote = p ? (p->team == 3 ? "CT" : (p->team == 2 ? "T" : nullptr)) : nullptr;
		const int slot = ActiveSlot(c);
		const CM::Item* it = p && Carried(st, slot) ? Selected(m, st, slot) : nullptr;
		s.detail = it ? Own(m_detail, std::string(SlotCaption(slot)) + " \xC2\xB7 " + it->name) : nullptr;
	}

	int Shortcuts(PanelCtx&, const Shortcut*& out) override {
		static const Shortcut keys[] = {
			// The arrows step through the list while searching. One short line each: the rows do not wrap.
			{ { "\xE2\x86\x91" }, 1, TX("Previous") },
			{ { "\xE2\x86\x93" }, 1, TX("Next") },
			{ { "Esc" }, 1, TX("Clear the search") },
		};
		out = keys;
		return (int)(sizeof(keys) / sizeof(keys[0]));
	}

	// Esc steps back one layer at a time: reset confirm -> all-players confirm -> search -> rarity filter.
	bool Escape(PanelCtx& c) override {
		State& st = SharedState();
		if (st.confirmReset) {
			st.confirmReset = false;
			return true;
		}
		if (st.confirmAgents >= 0) {
			st.confirmAgents = -1;
			return true;
		}
		const int slot = ActiveSlot(c);
		SlotState& s = st.slot[slot];
		if (s.query[0]) {
			s.query[0] = 0;
			st.listToTop = true;
			st.scrollToSel = true;
			return true;
		}
		if (!Grouped(slot) && s.rarity != 0) {
			s.rarity = 0;
			st.listToTop = true;
			st.scrollToSel = true;
			return true;
		}
		return false;
	}

	// What was not applied waits for the player until the section shows again.
	void Leave(PanelCtx& c) override {
		State& st = SharedState();
		Stash(c.m.customize, st);
		Discard(st);
	}

private:
	static const char* Own(std::string& slot, const std::string& text) {
		slot = text;
		return slot.c_str();
	}

	Workspace m_space;
	const char* m_key;
	std::string m_title, m_summary, m_detail;
	float m_fit = 0.0f;   // Studio: the list height's correction from last frame's fit (1080p px)
};

} // namespace

Section* MakeCustomizeSection() {
	static CustomizeSection s(Workspace::Camera, "camera.customize");
	return &s;
}

Section* MakeConfigCustomizeSection() {
	static CustomizeSection s(Workspace::Config, "config.customize");
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
