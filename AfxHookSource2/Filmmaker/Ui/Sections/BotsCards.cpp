// Config › Bots: the card bodies for Takes, Playback, the actor tools, Solid objects and Gun randomness.
// The console lines are the ones Panorama/ConfigHudBotsTabJs.h sent (`mirv_filmmaker takes ...`,
// `mirv_filmmaker props ...`); the layout follows the test loop instead of the old tab:
//
//   Takes     what the bots are doing and what the next pass plays, the transport (Record, Stop, Play
//             with their keys), one row per take with its own on/off switch, then the selected take:
//             its name, side, delay, guns, animation, and the actions that change the pass or remove it.
//   Playback  Loop and the path rule, the scene file (save, load, clear) and the demo pass.
//   Actors    the actor tools, then the animation picker (BotsPicker.cpp).
//   Solid objects, Gun randomness   the rules a test runs under.
//
// The transport, the state and the take rows are shared with the private-match layout (BotsDeck.h), so
// the test bar and its floating takes card show the same thing the card does.

#include "BotsUi.h"
#include "LookScene.h"
#include "RenderCommon.h"

#include <cmath>
#include <cstring>

namespace Filmmaker {
namespace Ui {
namespace Bots {

using M = BotsModel;

// ---------------------------------------------------------------------------------------------- shared

int SelectedCard(PanelCtx& c) { return std::clamp((int)c.Value("config.bots.card", 0.0f), 0, kCardCount - 1); }

void SelectCard(PanelCtx& c, int card) {
	c.Value("config.bots.card", 0.0f) = (float)card;
	c.ui.Touch();
}

int SelectedTake(PanelCtx& c) {
	const int n = (int)c.m.bots.takes.size();
	if (n == 0) return -1;
	const int i = (int)std::lround(c.Value("config.bots.take", -1.0f));
	return (i >= 0 && i < n) ? i : 0;
}

void SelectTake(PanelCtx& c, int take) {
	c.Value("config.bots.take", -1.0f) = (float)take;
	c.ui.Touch();
}

Picker& LocalPicker() {
	static Picker p;
	return p;
}

void OpenPicker(PanelCtx& c, int take) {
	LocalPicker().target = take;
	if (take >= 0) SelectTake(c, take);
	SelectCard(c, kActors);
	ShowGroup(c, "config.bots.anims.browse");
}

void UnavailableNote(PanelCtx& c, Column& col) {
	if (c.m.bots.available) return;
	NoticeBanner("unavailable", col, NoticeTone::Warn, T("Bots need a private match. They can't join a demo."));
}

// ---------------------------------------------------------------------------------------------- the loop

void RecordTake(PanelCtx& c) {
	// Recording yourself needs the game, not the editor: the panel closes, as it did in Panorama.
	c.ui.open = false;
	c.ui.Touch();
	c.act.Run("mvm_test menu off");
	c.act.Run("mirv_filmmaker takes record");
}

void StopTakes(PanelCtx& c) { c.act.Run("mirv_filmmaker takes stop"); }
void PlayTakes(PanelCtx& c) { c.act.Run("mirv_filmmaker takes play"); }
void ToggleLoop(PanelCtx& c) { c.act.Run("mirv_filmmaker takes loop %s", c.m.bots.loop ? "off" : "on"); }

namespace {

struct Gun { const char* cls; const char* name; };
const Gun kGuns[] = {
	{ "weapon_glock", "Glock-18" }, { "weapon_hkp2000", "P2000" }, { "weapon_usp_silencer", "USP-S" },
	{ "weapon_p250", "P250" }, { "weapon_elite", "Dual Berettas" }, { "weapon_fiveseven", "Five-SeveN" },
	{ "weapon_tec9", "Tec-9" }, { "weapon_cz75a", "CZ75-Auto" }, { "weapon_deagle", "Desert Eagle" },
	{ "weapon_revolver", "R8 Revolver" }, { "weapon_ak47", "AK-47" }, { "weapon_m4a1", "M4A4" },
	{ "weapon_m4a1_silencer", "M4A1-S" }, { "weapon_galilar", "Galil AR" }, { "weapon_famas", "FAMAS" },
	{ "weapon_aug", "AUG" }, { "weapon_sg556", "SG 553" }, { "weapon_awp", "AWP" }, { "weapon_ssg08", "SSG 08" },
	{ "weapon_scar20", "SCAR-20" }, { "weapon_g3sg1", "G3SG1" }, { "weapon_mp9", "MP9" }, { "weapon_mac10", "MAC-10" },
	{ "weapon_mp7", "MP7" }, { "weapon_mp5sd", "MP5-SD" }, { "weapon_ump45", "UMP-45" }, { "weapon_p90", "P90" },
	{ "weapon_bizon", "PP-Bizon" }, { "weapon_nova", "Nova" }, { "weapon_xm1014", "XM1014" }, { "weapon_mag7", "MAG-7" },
	{ "weapon_sawedoff", "Sawed-Off" }, { "weapon_m249", "M249" }, { "weapon_negev", "Negev" },
};
constexpr int kGunCount = (int)(sizeof(kGuns) / sizeof(kGuns[0]));

// What a take's row says under its name: side, length, the guns (and what they became), its state.
std::string TakeLine(const M::Take& t) {
	std::string s = std::string(t.team == 2 ? "T" : "CT") + ", " + TF("{0} seconds", Fmt("%.1f", (double)t.seconds));
	for (const std::string& w : t.weapons) {
		std::string gun = WeaponName(w);
		for (const auto& sw : t.swaps)
			if (sw.first == w) gun = TF("{0} as {1}", gun.c_str(), WeaponName(sw.second));
		s += ", " + gun;
	}
	if (!t.enabled) s += std::string(", ") + T("off");
	else if (t.holdFire) s += std::string(", ") + T("never fires");
	return s;
}

// The name of the take a target points at, or a stand-in when that take is gone.
const char* TargetName(const M& m, int take) {
	return take >= 0 && take < (int)m.takes.size() ? m.takes[take].name.c_str() : T("a take that is gone");
}

// What a take was told to do instead of what was recorded, for its row and its group's summary.
std::string DirectionLine(const M& m, const M::Take& t) {
	std::string s;
	const auto add = [&s](const std::string& part) { s += (s.empty() ? "" : ", ") + part; };
	if (t.walk == M::Take::You) add(T("follows you"));
	else if (t.walk == M::Take::OtherTake) add(TF("follows {0}", TargetName(m, t.walkTake)));
	else if (t.bends > 0) add(T("walk changed"));
	if (t.look == M::Take::You) add(T("looks at you"));
	else if (t.look == M::Take::OtherTake) add(TF("looks at {0}", TargetName(m, t.lookTake)));
	else if (t.look == M::Take::Spot) add(T("looks at a spot"));
	return s;
}

// A full-width button row.
bool WideButton(Column& col, const char* id, const char* label, ButtonKind kind, bool enabled, const char* tip = nullptr) {
	const Rect row = col.Row(Surf().controlH);
	const bool hit = Button(id, row, label, kind, enabled);
	if (tip && *tip) Tooltip(tip);
	return hit;
}

// The takes the next pass plays: the enabled ones.
float PlayLength(const M& m) {
	float len = 0.0f;
	for (const M::Take& t : m.takes)
		if (t.enabled) len = std::max(len, t.delay + t.seconds);
	return len;
}

// A label on the left and a number right-aligned in a slot sized for the widest reading, tabular figures.
void KeyValueRow(Column& col, const char* label, const char* value) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Rect row = col.Row(18.0f);
	const float slot = TextSize(FontRole::NumSmall, "00000.00 u").x;
	TextIn(dl, FontRole::Small, Rect(row.min.x, row.min.y, row.max.x - slot - S(8.0f), row.max.y), Ink::Muted, label, 0.0f);
	TextIn(dl, FontRole::NumSmall, Rect(row.max.x - slot, row.min.y, row.max.x, row.max.y), Ink::Muted, value, 1.0f);
}

// "Next pass" on the left, "2 / 3 · 16.5s" (takes that play, takes, length) right-aligned in a slot sized
// for the widest reading, in tabular figures: toggling a take changes the numbers and nothing else.
void PlanRow(Column& col, const M& m) {
	if (m.takes.empty()) return;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Rect row = col.Row(18.0f);
	const float slot = TextSize(FontRole::NumSmall, "000 / 000 \xC2\xB7 000.0s").x;
	TextIn(dl, FontRole::Small, Rect(row.min.x, row.min.y, row.max.x - slot - S(8.0f), row.max.y), Ink::Muted, T("Next pass"), 0.0f);
	// No length when a bot walks after someone: that pass runs until Stop.
	TextIn(dl, FontRole::NumSmall, Rect(row.max.x - slot, row.min.y, row.max.x, row.max.y), Ink::Muted,
		m.OpenEnded() ? Fmt("%d / %d", PlayCount(m), (int)m.takes.size())
			: Fmt("%d / %d \xC2\xB7 %.1fs", PlayCount(m), (int)m.takes.size(), (double)PlayLength(m)), 1.0f);
}

// What the line under the state says: the backend's own word when it has one, else what to do next.
std::string StateDetail(const M& m) {
	if (m.recording) return TF("Do what you want the bot to do. Press {0} or Stop to keep it.", m.recordKey.c_str());
	if (m.phase == "playing")
		return m.demoRecording ? std::string(T("Recording a demo of this pass. Stop ends it."))
			: m.OpenEnded() ? std::string(T("Move around: a bot is following. Stop ends the pass."))
			: std::string(T("Stay where you are. Stop ends the pass."));
	if (m.phase == "adding bots" || m.phase == "spawning") return T("The bots are joining the match.");
	if (!m.message.empty()) return m.message;
	if (m.takes.empty()) return TF("Stand where the bot should start, then press Record or {0}.", m.recordKey.c_str());
	return TF("Stand where you want to be, then press Play or {0}.", m.playKey.c_str());
}

// The state, drawn: a dot and what is happening, the pass's progress, then what to do next.
void StateBlock(Column& col, const M& m) {
	const bool ok = m.available;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const Rect row = col.Row(24.0f);
	const ImU32 tone = ok ? StateTone(m) : Ink::Faint;
	dl->AddCircleFilled(ImVec2(row.min.x + S(5.0f), row.Center().y), S(5.0f), tone);
	StateRow(dl, Rect(row.min.x + S(18.0f), row.min.y, row.max.x, row.max.y), m, ok, FontRole::BodyBold);

	// The bar is always there, so the rows under it stay put: filled by the pass, solid red while recording.
	const Rect bar = col.Take(4.0f);
	col.Gap(8.0f);
	const float rad = S(2.0f);
	dl->AddRectFilled(bar.min, bar.max, Wash(0x14), rad);
	const float p = Progress(m);
	if (m.recording) dl->AddRectFilled(bar.min, bar.max, Fade(Ink::Danger, 0.7f), rad);
	else if (p > 0.0f) dl->AddRectFilled(bar.min, ImVec2(bar.min.x + bar.W() * p, bar.max.y), Ink::Ok, rad);

	if (ok) {
		RenderParts::WrapText(col, FontRole::Small, StateDetail(m).c_str(), Ink::Muted);
		col.Gap(2.0f);
	}
}

// Record, Stop and Play, wide, each with its key. The next move is the accent one.
void Transport(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	const bool busy = m.phase != "idle" && m.phase != "finished";
	const bool playing = m.phase == "playing" && !m.recording;
	const Rect row = col.Row(36.0f);
	const float gap = S(6.0f);
	const float w = (row.W() - gap * 2.0f) / 3.0f;
	const Rect r0(row.min.x, row.min.y, row.min.x + w, row.max.y);
	const Rect r1(r0.max.x + gap, row.min.y, r0.max.x + gap + w, row.max.y);
	const Rect r2(r1.max.x + gap, row.min.y, row.max.x, row.max.y);

	const bool stopIsNext = m.recording || busy;
	if (Button("record", r0, T("Record"), m.recording ? ButtonKind::Danger : (m.takes.empty() ? ButtonKind::Primary : ButtonKind::Plain),
		ok && !m.recording, m.recordKey.c_str()))
		RecordTake(c);
	Tooltip(TF("Closes this panel and records everything you do from where you stand. Takes you already recorded play along. {0} does the same.",
		m.recordKey.c_str()));
	if (Button("stop", r1, T("Stop"), stopIsNext ? ButtonKind::Primary : ButtonKind::Plain, ok && (m.recording || busy)))
		StopTakes(c);
	Tooltip(T("Ends the recording and keeps it, or stops the bots where they are."));
	if (Button("play", r2, T("Play"), (!stopIsNext && !m.takes.empty()) ? ButtonKind::Primary : ButtonKind::Plain,
		ok && !m.takes.empty() && !m.recording, m.playKey.c_str()))
		PlayTakes(c);
	(void)playing;
	Tooltip(TF("Plays every take once as a real bot, while you stay where you are. A bot you killed comes back at its start. {0} does the same.",
		m.playKey.c_str()));
}

// One row per take, selected one marked, with the switch that leaves a take out of the pass.
void TakeRows(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	const int sel = SelectedTake(c);
	if (m.takes.empty()) {
		NoteRow(col, TF("Nothing recorded yet. Press Record or {0}, do something, then press it again.", m.recordKey.c_str()), Ink::Faint);
		return;
	}
	for (int i = 0; i < (int)m.takes.size(); ++i) {
		const M::Take& t = m.takes[i];
		std::string meta = TakeLine(t);
		if (const std::string directed = DirectionLine(m, t); !directed.empty()) meta += ", " + directed;
		bool on = t.enabled, changed = false;
		ListRowSpec spec;
		spec.name = t.name.c_str();
		spec.meta = meta.c_str();
		spec.trailing = t.hasBot ? T("Playing") : nullptr;
		spec.selected = i == sel;
		spec.marker = ListRowSpec::Marker::Dot;
		spec.markerColor = t.enabled ? Tone::Team(t.team) : Fade(Tone::Team(t.team), 0.4f);
		spec.hasSwitch = true;
		spec.switchOn = &on;
		spec.switchChanged = &changed;
		const float h = std::max(S(Metric::ListRowH), ListRowHeight(spec, col.Area().W()));
		const Rect r = col.Row(h / S(1.0f), true);
		ImGui::PushID(i);
		if (ListRow("take", r, spec)) SelectTake(c, i);
		Tooltip(T("Turn a take off to leave it out of the next pass without deleting it."));
		ImGui::PopID();
		if (changed && ok) c.act.Run("mirv_filmmaker takes enable %d %s", i + 1, on ? "on" : "off");
	}
}

// What a bot does instead of what was recorded: who it looks at, who it walks after, and the way to its
// walk in Scene. Everything else in the take (shots, jumps, grenades) still plays.
void DirectingRows(PanelCtx& c, Column& col, int sel) {
	const M& m = c.m.bots;
	const M::Take& t = m.takes[sel];
	const bool ok = m.available;
	const int n = sel + 1;

	// The choices: the fixed ones, then every other take.
	std::vector<int> others;
	for (int i = 0; i < (int)m.takes.size(); ++i)
		if (i != sel) others.push_back(i);
	const auto options = [&](std::vector<const char*> fixed) {
		for (int i : others) fixed.push_back(m.takes[i].name.c_str());
		return fixed;
	};
	const auto current = [&](int kind, int take, int fixed) {
		if (kind != M::Take::OtherTake) return kind == M::Take::Spot ? 2 : kind;
		for (int i = 0; i < (int)others.size(); ++i)
			if (others[i] == take) return fixed + i;
		return -1;
	};

	const char* own = t.placedActor ? T("As placed") : T("As recorded");
	const std::vector<const char*> look = options({ own, T("You"), T("The spot you look at now") });
	const int l = CfgCam::PickRow(col, "look", T("Looks at"), look.data(), (int)look.size(), current(t.look, t.lookTake, 3),
		T("a take that is gone"), ok, TX("Turns the bot's head and gun to someone the whole time. It still walks and shoots when you did."));
	if (l == 0) c.act.Run("mirv_filmmaker takes look %d off", n);
	else if (l == 1) c.act.Run("mirv_filmmaker takes look %d you", n);
	else if (l == 2) c.act.Run("mirv_filmmaker takes look %d here", n);
	else if (l > 2) c.act.Run("mirv_filmmaker takes look %d take %d", n, others[l - 3] + 1);

	const std::vector<const char*> walk = options({ own, T("After you") });
	const int w = CfgCam::PickRow(col, "walk", T("Walks"), walk.data(), (int)walk.size(), current(t.walk, t.walkTake, 2),
		T("a take that is gone"), ok, TX("Has the bot come along with someone until you press Stop. It keeps its own place near them and shoots at enemies it sees."));
	if (w == 0) c.act.Run("mirv_filmmaker takes walk %d off", n);
	else if (w == 1) c.act.Run("mirv_filmmaker takes walk %d you", n);
	else if (w > 1) c.act.Run("mirv_filmmaker takes walk %d take %d", n, others[w - 2] + 1);

	if (t.walk != M::Take::AsRecorded) {
		float d = t.walkDistance;
		if (CfgCam::ValueRow(col, { "distance", TX("Stays behind by"), 40, 600, 0, "u", false, TX("How far behind it walks, in game units. A player is 72 tall.") },
			t.walkDistance, d, ok))
			c.act.Run("mirv_filmmaker takes distance %d %.0f", n, (double)d);
		return; // its own walk is not used
	}
	if (t.placedActor) return;

	const char* labels[2] = { T("Change its walk"), T("Straighten") };
	const bool enabled[2] = { ok, ok && t.bends > 0 };
	const char* tips[2] = { T("Opens Scene with this walk drawn on the ground. Drag any part of the line to send the bot another way."),
		T("Removes every change, so the bot walks where you walked.") };
	const int b = FitButtonRow(col, "walkedit", nullptr, labels, 2, nullptr, enabled, tips);
	if (b == 0) {
		c.act.Run("mirv_filmmaker sceneeditor on");
		c.act.Run("mirv_filmmaker sceneeditor select track %d", sel);
		c.act.Run("mirv_filmmaker sceneeditor mode path");
		NavigateTo(c, "config.scene", "config.scene.placement");
		// The walk's own rows are on the Actor tab. Set by its key alongside NavigateTo so frame 0 opens
		// the Actor tab immediately while Scene Editor enables asynchronously.
		c.ui.values["tab.config.scene.placement.5"] = 0.0f;
	} else if (b == 1) {
		c.act.Run("mirv_filmmaker takes straighten %d", n);
	}
}

// The rename field's text and transient destructive confirmations (never persisted in ShellState).
struct TakeUi {
	int take = -2;
	std::string name;
	char buf[48] = {};
	int confirmDelete = -1;
	bool confirmLoad = false;
	bool confirmClear = false;
};
TakeUi& LocalTake() {
	static TakeUi t;
	return t;
}

std::string TrimAscii(const char* s) {
	if (!s) return std::string();
	const char* a = s;
	while (*a == ' ' || *a == '\t') ++a;
	const char* b = a + std::strlen(a);
	while (b > a && (b[-1] == ' ' || b[-1] == '\t')) --b;
	return std::string(a, b);
}

} // namespace

bool CancelPendingConfirm() {
	TakeUi& ui = LocalTake();
	if (ui.confirmDelete >= 0) { ui.confirmDelete = -1; return true; }
	if (ui.confirmLoad) { ui.confirmLoad = false; return true; }
	if (ui.confirmClear) { ui.confirmClear = false; return true; }
	return false;
}

void ClearTransientState() {
	TakeUi& ui = LocalTake();
	ui.confirmDelete = -1;
	ui.confirmLoad = false;
	ui.confirmClear = false;
}

const char* WeaponName(const std::string& cls) {
	for (const Gun& g : kGuns)
		if (cls == g.cls) return g.name;
	std::string s = cls;
	if (s.compare(0, 7, "weapon_") == 0) s.erase(0, 7);
	else if (s.compare(0, 5, "item_") == 0) s.erase(0, 5);
	return Fmt("%s", s.c_str());
}

const char* Clock(float seconds) {
	const int s = std::max(0, (int)std::floor(seconds));
	return Fmt("%d:%02d", s / 60, s % 60);
}

int PlayCount(const M& m) {
	int n = 0;
	for (const M::Take& t : m.takes) n += t.enabled ? 1 : 0;
	return n;
}

bool Active(const M& m) { return m.recording || m.phase == "playing" || m.phase == "spawning" || m.phase == "adding bots"; }

std::string StateLabel(const M& m) {
	if (m.recording) return T("Recording");
	if (m.phase == "playing") return T("Playing");
	if (m.phase == "adding bots") return T("Adding bots...");
	if (m.phase == "spawning") return T("Getting ready...");
	if (m.phase == "finished") return T("Finished");
	return m.takes.empty() ? T("No takes yet") : T("Ready");
}

std::string StateClock(const M& m) {
	if (m.recording) return Clock(m.recSeconds);
	if (m.phase == "playing" && m.OpenEnded()) return Clock(m.sceneSeconds);
	if (m.phase == "playing") return Fmt("%s / %s", Clock(m.sceneSeconds), Clock(m.lengthSeconds));
	return std::string();
}

std::string StateTitle(const M& m) {
	const std::string clock = StateClock(m);
	return clock.empty() ? StateLabel(m) : StateLabel(m) + " " + clock;
}

void StateRow(ImDrawList* dl, const Rect& r, const M& m, bool ok, FontRole labelRole) {
	// The clock sits in a slot as wide as the widest it can read, in tabular figures, so the running
	// time never moves the label or anything beside the row.
	const float slot = TextSize(FontRole::NumSmall, "00:00 / 00:00").x;
	const ImU32 ink = ok ? Ink::Strong : Ink::Muted;
	TextIn(dl, labelRole, Rect(r.min.x, r.min.y, r.max.x - slot - S(8.0f), r.max.y), ink,
		ok ? StateLabel(m).c_str() : T("Bots need a private match"), 0.0f);
	const std::string clock = ok ? StateClock(m) : std::string();
	if (!clock.empty()) TextIn(dl, FontRole::NumSmall, Rect(r.max.x - slot, r.min.y, r.max.x, r.max.y), Ink::Muted, clock.c_str(), 1.0f);
}

float StateSlotWidth() { return TextSize(FontRole::NumSmall, "00:00 / 00:00").x; }

float StateLabelWidth(FontRole role) {
	float w = 0.0f;
	for (const char* s : { T("Recording"), T("Playing"), T("Adding bots..."), T("Getting ready..."), T("Finished"), T("No takes yet"),
			T("Ready"), T("Bots need a private match") })
		w = std::max(w, TextSize(role, s).x);
	return w;
}

ImU32 StateTone(const M& m) {
	if (m.recording) return Ink::Danger;
	if (m.phase == "playing") return Ink::Ok;
	if (m.phase == "adding bots" || m.phase == "spawning") return Ink::Warn;
	return m.takes.empty() ? Ink::Faint : Ink::Muted;
}

float Progress(const M& m) {
	if (m.phase != "playing" || m.recording || m.lengthSeconds <= 0.0f || m.OpenEnded()) return -1.0f;
	return std::clamp(m.sceneSeconds / m.lengthSeconds, 0.0f, 1.0f);
}

std::string StatusSentence(const M& m) {
	if (m.recording) return TF("Recording {0}. Press Stop or {1} when you are done.", Clock(m.recSeconds), m.recordKey.c_str());
	if (m.phase == "playing" && m.OpenEnded()) return TF("Playing {0}. Press Stop to end it.", Clock(m.sceneSeconds));
	if (m.phase == "playing")
		return m.demoRecording ? TF("Playing {0} of {1}, recording a demo.", Clock(m.sceneSeconds), Clock(m.lengthSeconds))
			: TF("Playing {0} of {1}.", Clock(m.sceneSeconds), Clock(m.lengthSeconds));
	if (m.phase == "adding bots") return T("Adding bots...");
	if (m.phase == "spawning") return T("Getting ready...");
	if (!m.message.empty()) return m.message;
	return m.takes.empty() ? T("Go to the spot, then press Record.") : T("Ready. Stand where you want to be, then press Play.");
}

// ---------------------------------------------------------------------------------------------- summaries

std::string TakesCardSummary(const M& m) {
	if (m.recording) return T("Recording");
	if (m.phase == "playing") return T("Playing");
	if (m.takes.empty()) return T("Nothing yet");
	return std::string(TN((int)m.takes.size(), "{0} take", "{0} takes"));
}

std::string PlaybackSummary(const M& m) {
	const char* follow = m.follow == "on" ? T("Always on the path") : (m.follow == "off" ? T("Never on the path") : T("Auto path"));
	return std::string(m.loop ? T("Loops") : T("Plays once")) + kDot + follow;
}

std::string TakesSummary(const M& m) {
	return m.takes.empty() ? std::string(T("None")) : std::string(TN((int)m.takes.size(), "{0} take", "{0} takes"));
}

std::string ObjectsSummary(const M& m) { return TF("{0} solid", m.solidCount); }

std::string GunSummary(const M& m) {
	if (m.noSpread) return T("No spread");
	const int r = (int)std::lround(m.recoilRandom);
	return r < 100 ? std::string(TF("Recoil {0}%", r)) : std::string(T("Normal##recoil"));
}

// ---------------------------------------------------------------------------------------------- the takes deck

void Deck(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	TakeRows(c, col);
	col.Gap(4.0f);
	PlanRow(col, m);
	if (Look::SwitchPress(col, "loop", TX("Loop"), m.loop,
		TX("Plays again from the start after the last take ends. When this is off, bots stay where their takes ended."), m.available))
		ToggleLoop(c);
	if (WideButton(col, "edit", T("Edit takes"), ButtonKind::Plain, true, T("Opens Bots to rename, retime or remove the selected take."))) {
		c.ui.workspace = Workspace::Config;
		c.ui.section[(int)Workspace::Config] = "config.bots";
		SelectCard(c, kTakes);
	}
}

// ---------------------------------------------------------------------------------------------- takes

void TakesCard(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	UnavailableNote(c, col);

	if (Group(c, col, "config.bots.takes.play", T("Record and play"), true, StateTitle(m).c_str())) {
		StateBlock(col, m);
		Transport(c, col);
		PlanRow(col, m);
		if (Look::SwitchPress(col, "loop", TX("Loop"), m.loop,
			TX("Plays again from the start after the last take ends. When this is off, bots stay where their takes ended."), ok))
			ToggleLoop(c);
	}

	const int sel = SelectedTake(c);
	const M::Take* t = sel >= 0 ? &m.takes[sel] : nullptr;
	TakeUi& ui = LocalTake();
	if (ui.confirmDelete != sel) ui.confirmDelete = -1;

	if (Group(c, col, "config.bots.takes.list", T("Takes"), true, TakesSummary(m).c_str())) {
		TakeRows(c, col);
		// Which takes the next pass plays: one alone, or all of them again.
		if (m.takes.size() > 1) {
			const bool alreadySolo = PlayCount(m) == 1 && sel >= 0 && sel < (int)m.takes.size() && m.takes[sel].enabled;
			const char* labels[2] = { T("Only this take"), T("Turn all on") };
			const bool enabled[2] = { ok && !alreadySolo, ok && PlayCount(m) < (int)m.takes.size() };
			const char* tips[2] = { T("Turns every other take off, so the next pass plays this one alone."),
				T("Puts every take back in the next pass.") };
			const int press = FitButtonRow(col, "which", nullptr, labels, 2, nullptr, enabled, tips);
			if (press == 0) {
				for (int i = 0; i < (int)m.takes.size(); ++i) c.act.Run("mirv_filmmaker takes enable %d %s", i + 1, i == sel ? "on" : "off");
			} else if (press == 1) {
				for (int i = 0; i < (int)m.takes.size(); ++i)
					if (!m.takes[i].enabled) c.act.Run("mirv_filmmaker takes enable %d on", i + 1);
			}
		}
	}

	if (!t) {
		if (Group(c, col, "config.bots.takes.take", T("Selected take"), true))
			NoteRow(col, T("Record a take and its settings show here."), Ink::Faint);
		return;
	}

	const bool en = ok;
	const int n = sel + 1;
	if (Group(c, col, "config.bots.takes.take", T("Selected take"), true, t->name.c_str())) {
		// The name: Enter or Rename sends it. The bin beside it removes the take, after asking.
		if (ui.take != sel || ui.name != t->name) {
			ui.take = sel;
			ui.name = t->name;
			std::snprintf(ui.buf, sizeof(ui.buf), "%s", t->name.c_str());
		}
		{
			const Rect row = col.Row(Surf().controlH);
			const float bw = ButtonWidth(T("Rename")), gap = S(6.0f), delGap = S(10.0f), ib = std::max(row.H(), S(24.0f));
			const bool enter = CfgCam::NameField("name", Rect(row.min.x, row.min.y, row.max.x - ib - delGap - bw - gap, row.max.y), ui.buf,
				(int)sizeof(ui.buf), T("Take name"));
			const std::string trimmed = TrimAscii(ui.buf);
			const bool changed = !trimmed.empty() && ui.name != trimmed;
			const bool press = Button("rename", Rect(row.max.x - ib - delGap - bw, row.min.y, row.max.x - ib - delGap, row.max.y), T("Rename"),
				ButtonKind::Plain, en && changed);
			if ((press || (enter && en)) && changed) c.act.Run("mirv_filmmaker takes name %d \"%s\"", n, trimmed.c_str());
			if (IconButton("delete", Rect(row.max.x - ib, row.min.y, row.max.x, row.max.y), Icon::Trash, ButtonKind::Danger, en,
				T("Delete this take")))
				ui.confirmDelete = sel;
		}
		if (ui.confirmDelete == sel) {
			const int r = ConfirmRow(col, "confirmdelete", TF("Delete {0}? It leaves the scene and this cannot be undone.", t->name.c_str()),
				T("Delete take"));
			if (r != 0) ui.confirmDelete = -1;
			if (r == 1) {
				c.act.Run("mirv_filmmaker takes delete %d", n);
				SelectTake(c, m.takes.size() > 1 ? std::min(sel, (int)m.takes.size() - 2) : -1);
				return;
			}
		}

		const char* teams[2] = { "T", "CT" };
		int team = t->team == 2 ? 0 : 1;
		if (SegmentedRow("team", col, T("Team"), teams, 2, team, en)) c.act.Run("mirv_filmmaker takes team %d %s", n, team == 0 ? "t" : "ct");

		float delay = t->delay;
		if (CfgCam::ValueRow(col, { "delay", TX("Starts after"), 0, 30, 1, "s", false, TX("Holds this take back, so it lines up with the others.") },
			t->delay, delay, en))
			c.act.Run("mirv_filmmaker takes delay %d %.1f", n, (double)delay);

		if (Look::SwitchPress(col, "holdfire", TX("Never fires"), t->holdFire, TX("Plays everything else in the take, without shooting or throwing."), en))
			c.act.Run("mirv_filmmaker takes holdfire %d %s", n, t->holdFire ? "off" : "on");

		// The Player model: Default, then every agent.
		std::vector<const char*> agents;
		agents.reserve(m.agents.size() + 1);
		agents.push_back(T("Default"));
		int current = 0;
		for (size_t a = 0; a < m.agents.size(); ++a) {
			agents.push_back(m.agents[a].name.c_str());
			if (!t->agent.empty() && t->agent == m.agents[a].model) current = (int)a + 1;
		}
		if (!t->agent.empty() && current == 0) current = -1;   // a model the list does not name
		const int pick = CfgCam::PickRow(col, "agent", T("Player model"), agents.data(), (int)agents.size(), current,
			t->agent.c_str(), en, TX("The character this bot appears as. The performance stays the same."));
		if (pick >= 0) c.act.Run("mirv_filmmaker takes model %d %s", n, pick == 0 ? "-" : m.agents[pick - 1].model.c_str());

		// One row per gun used in the take: its name is the recorded gun, its value what the bot holds.
		const char* swaps[kGunCount + 1];
		swaps[0] = T("Same gun");
		for (int g = 0; g < kGunCount; ++g) swaps[g + 1] = kGuns[g].name;
		for (size_t w = 0; w < t->weapons.size(); ++w) {
			const std::string& cls = t->weapons[w];
			int cur = 0;
			for (const auto& sw : t->swaps)
				if (sw.first == cls)
					for (int g = 0; g < kGunCount; ++g)
						if (sw.second == kGuns[g].cls) cur = g + 1;
			ImGui::PushID((int)w);
			const int p = CfgCam::PickRow(col, "gun", WeaponName(cls), swaps, kGunCount + 1, cur, nullptr, en,
				TX("The gun this bot holds whenever you held this one. It still fires at its own speed, from the next time you press Play."));
			ImGui::PopID();
			if (p >= 0) c.act.Run("mirv_filmmaker takes weapon %d %s %s", n, cls.c_str(), p == 0 ? "-" : kGuns[p - 1].cls);
		}

		std::string anim;
		if (!t->animClip.empty())
			anim = TF("Animation: {0} ({1}x{2})", t->animClip.c_str(), Fmt("%.2f", (double)t->animSpeed),
				t->animLoop ? Fmt(", %s", T("loop")) : "");
		else
			anim = T("Animation: none (uses movement)");
		if (t->animCueCount > 1) anim += std::string(kDot) + TN(t->animCueCount, "{0} cue", "{0} cues");
		Look::Status(col, anim.c_str(), Ink::Faint);
		const char* animLabels[2] = { T("Pick animation..."), T("Clear animation") };
		const bool animOk[2] = { en, en && !t->animClip.empty() };
		const int a = FitButtonRow(col, "anim", T("Animation"), animLabels, 2, nullptr, animOk);
		if (a == 0) OpenPicker(c, sel);
		else if (a == 1) c.act.Run("mirv_filmmaker takes anim clear %d", n);

		// What the bot did last pass: two readouts in fixed slots, so changing numbers move nothing.
		if (t->hasBot) {
			KeyValueRow(col, T("Furthest from the recording"), Fmt("%.2f u", (double)t->maxDrift));
			KeyValueRow(col, T("Deaths"), Fmt("%d", t->deaths));
		}
	}

	const std::string directed = DirectionLine(m, *t);
	if (Group(c, col, "config.bots.takes.direct", T("Directing"), true, directed.empty() ? T("As recorded") : directed.c_str()))
		DirectingRows(c, col, sel);
}

// ---------------------------------------------------------------------------------------------- playback

void PlaybackCard(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	UnavailableNote(c, col);

	if (Group(c, col, "config.bots.playback.rules", T("Playback"), true, PlaybackSummary(m).c_str())) {
		if (Look::SwitchPress(col, "loop", TX("Loop"), m.loop,
			TX("Plays again from the start after the last take ends. When this is off, bots stay where their takes ended."), ok))
			ToggleLoop(c);

		static const char* const kFollow[3] = { "auto", "on", "off" };
		const char* follow[3] = { T("Auto"), T("Always"), T("Never") };
		int f = m.follow == "on" ? 1 : (m.follow == "off" ? 2 : 0);
		if (SegmentedRow("follow", col, T("Stay on the path"), follow, 3, f, ok)) c.act.Run("mirv_filmmaker takes follow %s", kFollow[f]);
		Tooltip(T("Auto keeps a take on its recorded path only when its gun was swapped. Always ignores anything placed in the way later."));

		if (Look::SwitchPress(col, "paths", TX("Show walk paths"), m.showPaths,
			TX("Draws where each bot walks on the ground, while this menu is open or you fly the free camera. Never in a recording."), ok))
			c.act.Run("mirv_filmmaker takes paths %s", m.showPaths ? "off" : "on");
	}

	const char* fileSummary = m.takesUnsaved ? T("Unsaved changes") : (m.sceneSaved ? T("Saved") : nullptr);
	if (Group(c, col, "config.bots.playback.file", T("Scene file"), true, fileSummary)) {
		TakeUi& ui = LocalTake();
		if (ok && m.takesUnsaved)
			NoticeBanner("unsaved", col, NoticeTone::Warn, T("Unsaved changes. Save to keep them for this map."));
		// Loading over takes that were never saved asks first (transient confirm state, never persisted).
		if (!m.takesUnsaved || !ok) ui.confirmLoad = false;
		if (ui.confirmLoad) {
			const int r = ConfirmRow(col, "load", T("Replace the current takes with the saved scene?"), T("Load"));
			if (r == 1) c.act.Run("mirv_filmmaker takes load scene");
			if (r != 0) ui.confirmLoad = false;
		} else {
			const char* labels[2] = { T("Save"), T("Load") };
			const bool enabled[2] = { ok, ok && m.sceneSaved };
			const char* tips[2] = { T("Saves the takes and placed objects as this map's scene file."),
				ok && !m.sceneSaved ? T("No saved scene for this map yet.") : T("Replaces the takes with the scene file saved for this map.") };
			const int press = FitButtonRow(col, "scenefile", nullptr, labels, 2, nullptr, enabled, tips);
			if (press == 0) c.act.Run("mirv_filmmaker takes save scene");
			else if (press == 1) {
				if (m.takesUnsaved) ui.confirmLoad = true;
				else c.act.Run("mirv_filmmaker takes load scene");
			}
		}
		NoteRow(col, ok && !m.sceneSaved ? T("No saved scene for this map yet.") : T("The scene is saved per map."));
		if (!ok || m.takes.empty()) ui.confirmClear = false;
		if (ConfirmedButton(col, "clear", ui.confirmClear, T("Clear all takes"),
			T("Clear every take from the scene? The bots leave and this cannot be undone."), T("Clear all takes"), ok && !m.takes.empty()))
			c.act.Run("mirv_filmmaker takes clear");
	}

	if (Group(c, col, "config.bots.playback.demo", T("Demo"), true)) {
		if (WideButton(col, "demo", T("Record demo"), ButtonKind::Plain, ok && !m.takes.empty(),
			T("Plays one pass from the start and records it to a demo file. Open it from the demo browser.")))
			c.act.Run("mirv_filmmaker takes demo");
	}
}

// ---------------------------------------------------------------------------------------------- actors

void ActorsCard(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	UnavailableNote(c, col);

	if (Group(c, col, "config.bots.actors.tools", T("Actor tools"), true)) {
		if (WideButton(col, "place", T("Place actor where looking"), ButtonKind::Plain, ok,
			T("Places a bot under your crosshair, facing you.")))
			c.act.Run("mirv_filmmaker takes actor place");
		if (WideButton(col, "follower", T("Add a bot that follows you"), ButtonKind::Plain, ok,
			T("Adds a bot that comes along with you until you press Stop and shoots at enemies it sees. Takes > Directing changes who it follows and how closely.")))
			c.act.Run("mirv_filmmaker takes actor follow");
		float spread = m.botSpread;
		if (CfgCam::ValueRow(col, { "botspread", TX("How far they spread"), 0, 3000, 0, "u", false,
				TX("How far from you bots may go to take their own route. At 0 they stay near you.") }, m.botSpread, spread, ok))
			c.act.Run("mirv_filmmaker takes botspread %.0f", (double)spread);
		if (Look::SwitchPress(col, "botdamage", TX("Following bots do damage"), m.botDamage,
			TX("When off, their shots hurt nobody and only you can kill them."), ok))
			c.act.Run("mirv_filmmaker takes botdamage %s", m.botDamage ? "off" : "on");
		if (Look::SwitchPress(col, "thirdperson", TX("Third-person preview"), m.thirdPerson,
			TX("Shows your character from behind, so you can watch its animation while you move or record."), ok))
			c.act.Run("mirv_filmmaker takes thirdperson %s", m.thirdPerson ? "off" : "on");
	}
	PickerCard(c, col);
}

// ---------------------------------------------------------------------------------------------- solid objects

void ObjectsCard(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	UnavailableNote(c, col);
	if (Group(c, col, "config.bots.objects", T("Solid objects"), true, ObjectsSummary(m).c_str())) {
		if (Look::SwitchPress(col, "solidnew", TX("New props are solid"), m.solidNew, nullptr, ok))
			c.act.Run("mirv_filmmaker props solidnew %s", m.solidNew ? "off" : "on");
		const char* labels[3] = { T("Place props"), T("Make all solid"), T("Make none solid") };
		const bool enabled[3] = { ok, ok, ok && m.solidCount > 0 };
		const int press = FitButtonRow(col, "solid", nullptr, labels, 3, nullptr, enabled);
		if (press == 0) {
			// Props are placed from Config › Look's Scene objects card (Panorama: the ENVIRONMENT tab).
			OpenLookCard(c, LookCard::Objects);
		} else if (press == 1) {
			c.act.Run("mirv_filmmaker props solidall on");
		} else if (press == 2) {
			c.act.Run("mirv_filmmaker props solidall off");
		}
	}
}

// ---------------------------------------------------------------------------------------------- gun randomness

void GunCard(PanelCtx& c, Column& col) {
	const M& m = c.m.bots;
	const bool ok = m.available;
	UnavailableNote(c, col);
	if (Group(c, col, "config.bots.gun", T("Gun randomness"), true, GunSummary(m).c_str())) {
		if (Look::SwitchPress(col, "nospread", TX("No random spread"), m.noSpread,
			TX("Every bullet goes exactly where the gun points. Recoil itself is unchanged. Helps a recorded frag land the same way on every loop."), ok))
			c.act.Run("mirv_filmmaker takes nospread %s", m.noSpread ? "off" : "on");
		float v = m.recoilRandom;
		if (CfgCam::ValueRow(col, { "recoil", TX("Recoil randomness"), 0, 100, 0, "%", false,
			TX("How far each shot strays from the gun's recoil pattern. 0% follows the pattern exactly.") },
			m.recoilRandom, v, ok))
			c.act.Run("mirv_filmmaker takes recoilrandom %d", (int)std::lround(v));
	}
}

} // namespace Bots
} // namespace Ui
} // namespace Filmmaker
