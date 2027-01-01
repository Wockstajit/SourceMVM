// Config › Look's scene cards (LookScene.h): the entry points LookSection.cpp forwards to, ROUND
// HEAT MAP (Panorama/ConfigHudHeatmapJs.h) and the MAP card (ConfigHudAltEnvironmentJs.h, the card
// half; the map view is in LookSceneOverlay.cpp). SCENE OBJECTS is LookSceneObjects.cpp and
// LookSceneLibrary.cpp. Engine-free.

#include "LookSceneUi.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace Filmmaker {
namespace Ui {

using namespace LookSc;

namespace {

const char* const kDot = " \xC2\xB7 ";

std::string ObjectsSummary(const SO& m) {
	int meshes = 0, lights = 0, cameras = 0;
	for (const SO::EnvObject& o : m.objects) {
		if (o.IsLight()) ++lights;
		else if (o.IsCamera()) ++cameras;
		else ++meshes;
	}
	std::string out;
	const auto add = [&out](const std::string& part) { out += (out.empty() ? "" : kDot) + part; };
	if (!m.props.empty()) add(TN((int)m.props.size(), "{0} asset", "{0} assets"));
	if (meshes) add(TN(meshes, "{0} mesh", "{0} meshes"));
	if (lights) add(TN(lights, "{0} light", "{0} lights"));
	if (cameras) add(TN(cameras, "{0} camera", "{0} cameras"));
	return out.empty() ? std::string(T("Nothing placed")) : out;
}

const char* TeamsWord(const std::string& teams) {
	return teams == "t" ? "T" : teams == "ct" ? "CT" : T("Everyone");
}

std::string HeatSummary(const SO& m) {
	if (!m.heat.on) return T("Off");
	return std::string(TeamsWord(m.heat.teams)) + kDot + std::to_string((int)std::lround(m.heat.radius)) + "u";
}

std::string OwnTitle(const SO::AltEnv& a) {
	return !a.demoTitle.empty() ? a.demoTitle : !a.demoMap.empty() ? a.demoMap : std::string(T("its own map"));
}

std::string MapSummary(const SO& m) {
	const SO::AltEnv& a = m.alt;
	if (!a.demo) return T("Open a demo");
	if (a.enabled) return TF("On {0}", (!a.appliedTitle.empty() ? a.appliedTitle : a.applied).c_str());
	if (!a.pick.empty()) return TF("{0} \xC2\xB7 not played yet", (!a.pickTitle.empty() ? a.pickTitle : a.pick).c_str());
	return T("Its own map");
}

std::string Upper(const std::string& s) {
	std::vector<char> buf(s.size() * 2 + 8);
	ToUpper(s.c_str(), buf.data(), (int)buf.size());
	return buf.data();
}

void HeatCmd(PanelCtx& c, const char* what) { c.act.Run("mirv_filmmaker heatmap %s quiet", what); }

const char* HeatStatus(const SO::HeatMap& h, std::string& buf) {
	if (!h.on) return nullptr;
	if (h.state == "nodemo") return T("Open a demo to see where its players walked.");
	if (h.state == "loading") return T("Reading the rounds from the demo...");
	if (h.state == "error") { buf = TF("This demo could not be read. {0}", h.error.c_str()); return buf.c_str(); }
	if (h.state == "noround") return T("No round has started yet at this point of the demo.");
	if (h.state == "warmup") return T("Warmup, before the match started.");
	if (h.state != "ready") return nullptr;
	buf = h.players == 0 ? TF("Round {0} of {1}. Nobody walked near the camera.", h.round, h.rounds) : TF("Round {0} of {1}.", h.round, h.rounds);
	return buf.c_str();
}

// One figure the way the card sent it: 0 for anything that rounds to nothing.
std::string Fixed(float v, int decimals) {
	if (std::fabs(v) < 0.0005f) return "0";
	char b[32];
	std::snprintf(b, sizeof(b), "%.*f", decimals, (double)v);
	return b;
}

} // namespace

// ================================================================================== MAP's draft

void LookSc::SyncAltDraft(PanelCtx& c) {
	State& s = St();
	if (s.altSyncFrame == ImGui::GetFrameCount()) return;
	s.altSyncFrame = ImGui::GetFrameCount();
	if (s.mvDrag == 1 || s.mvDrag == 2) return;
	if (!s.altDragging || ImGui::GetTime() - s.altLastSend > 0.4) {
		s.altDragging = false;
		for (int i = 0; i < 4; ++i) s.altDraft[i] = c.m.sceneObjects.alt.draft[i];
	}
}

void LookSc::SendAltDraft(PanelCtx& c) {
	const State& s = St();
	Alt(c, "align %s %s %s %s quiet", Fixed(s.altDraft[0], 1).c_str(), Fixed(s.altDraft[1], 1).c_str(), Fixed(s.altDraft[2], 1).c_str(),
		Fixed(s.altDraft[3], 2).c_str());
}

// ================================================================================== the inspectors

void LookSc::HeatMapInspector(PanelCtx& c, Column& col) {
	const SO::HeatMap& h = c.m.sceneObjects.heat;
	if (Group(c, col, "config.look.scene.heat", T("Round heat map"), true, HeatSummary(c.m.sceneObjects).c_str())) {
		float v = 0.0f;
		if (Slider(c, col, "area", T("Area"), h.radius, 256, 4096, 0, "u",
				T("How far around the camera the floor is painted. It follows the camera as you move."), true, v)) {
			char b[48];
			std::snprintf(b, sizeof(b), "radius %d", (int)std::lround(v));
			HeatCmd(c, b);
		}
		static const char* const kTeams[3] = { "all", "t", "ct" };
		const char* teams[3] = { T("Everyone"), "T", "CT" };
		int cur = h.teams == "t" ? 1 : h.teams == "ct" ? 2 : 0;
		if (SegmentedRow("teams", col, T("Players"), teams, 3, cur)) {
			char b[32];
			std::snprintf(b, sizeof(b), "teams %s", kTeams[cur]);
			HeatCmd(c, b);
		}
		Tooltip(T("Whose paths are painted."));
		std::string buf;
		if (const char* st = HeatStatus(h, buf)) Note(col, st, Ink::Faint);
	}
}

void LookSc::MapInspector(PanelCtx& c, Column& col) {
	State& s = St();
	const SO::AltEnv& a = c.m.sceneObjects.alt;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	s.mapFrame = ImGui::GetFrameCount();
	SyncAltDraft(c);
	const std::string own = OwnTitle(a);
	const std::string picked = !a.pick.empty() ? (!a.pickTitle.empty() ? a.pickTitle : a.pick) : std::string();
	const bool picking = !a.pick.empty();

	if (Group(c, col, "config.look.scene.map", T("Plays on"), true)) {
		// The map's name and where it comes from, with Choose map beside them.
		const char* choose = T("Choose map");
		const float cw = ButtonWidth(choose);
		const Rect r = col.Row(44.0f);
		const std::string name = !picked.empty() ? picked : TF("{0} (its own map)", own.c_str());
		const std::string sub = !a.demo ? std::string(T("Open a demo to choose a map for it."))
			: picking ? (!a.pickAddon.empty() ? TF("{0} \xC2\xB7 Workshop item {1}", a.pick.c_str(), a.pickAddon.c_str())
				: TF("{0} \xC2\xB7 installed with CS2", a.pick.c_str()))
			: std::string(T("The demo plays on the map it was recorded on."));
		char buf[256];
		const float tw = r.W() - cw - S(10.0f);
		Text(dl, FontRole::BodyBold, ImVec2(r.min.x, r.min.y + S(4.0f)), Ink::Strong, Ellipsize(FontRole::BodyBold, name.c_str(), tw, buf, sizeof(buf)));
		Text(dl, FontRole::Small, ImVec2(r.min.x, r.min.y + S(24.0f)), Ink::Muted, Ellipsize(FontRole::Small, sub.c_str(), tw, buf, sizeof(buf)));
		const float bh = S(Surf().controlH);
		if (Button("choose", Rect(r.max.x - cw, r.Center().y - bh * 0.5f, r.max.x, r.Center().y + bh * 0.5f), choose, ButtonKind::Plain, a.demo)) {
			Alt(c, "view on");
			Alt(c, "maps");
		}
		Tooltip(T("Opens the map view: the maps installed and from the Workshop on the left, both maps seen from above on the right."));

		// The status, then play and back.
		std::string status = !a.error.empty() ? a.error : a.status;
		if (status.empty() && picking && a.dirty && a.enabled) status = T("Changed since it was played. Press the button to play it this way.");
		if (status.empty() && !a.feetStatus.empty() && a.view) status = a.feetStatus;
		if (!status.empty()) Note(col, status.c_str(), !a.error.empty() ? Ink::Danger : Ink::Faint);
		const bool playing = a.enabled && a.copy && !a.dirty;
		const std::string title = Upper(!picked.empty() ? picked : own);
		const std::string play = a.building ? TF("WRITING THE DEMO FOR {0} {1}%", title.c_str(), std::to_string((int)std::lround(a.progress * 100.0f)).c_str())
			: playing ? TF("PLAYING ON {0}", title.c_str()) : TF("PLAY ON {0}", title.c_str());
		const std::string back = TF("BACK TO {0}", Upper(own).c_str());
		const char* labels[2] = { play.c_str(), back.c_str() };
		const ButtonKind kinds[2] = { ButtonKind::Primary, ButtonKind::Plain };
		const bool en[2] = { picking && a.demo && !a.building && !playing, a.enabled };
		const char* tips[2] = { T("Reopens the demo on the chosen map at the same moment. The map loads like any level, so nothing stutters while the demo plays."), nullptr };
		for (int i = 0; i < 2; ++i) {
			const int hit = ButtonRow(col, i ? "back" : "play", &labels[i], 1, &kinds[i], &en[i], &tips[i]);
			if (hit == 0) Alt(c, i ? "off" : "apply");
		}
	}

	if (Group(c, col, "config.look.scene.map.align", T("Line them up"), true)) {
		AlignRows(c, col, false);
		{
			const char* labels[1] = { a.view ? T("Hide map view") : T("Show map view") };
			const bool en[1] = { a.demo };
			const int hit = ButtonRow(col, "view", labels, 1, nullptr, en);
			if (hit == 0) Alt(c, a.view ? "view off" : "view on");
		}
		bool props = a.props;
		if (SwitchRow("props", col, T("Demo map props"), props, props ? T("On") : T("Off"), picking)) Alt(c, "props toggle");
		Tooltip(T("Doors, props and breakables from the demo's own map. On another map they float where they were; Off hides them. Ones that would draw as ERROR stay hidden."));
	}
}

void LookSc::AlignRows(PanelCtx& c, Column& col, bool compact) {
	State& s = St();
	const SO::AltEnv& a = c.m.sceneObjects.alt;
	const bool picking = !a.pick.empty();
	{
		std::string fit;
		if (picking && !a.haveFit) fit = T("Open the map view to see how well the maps line up.");
		else if (picking)
			fit = a.fitSamples ? TF("Floor match {0}% \xC2\xB7 walked paths on the map {1}%", (int)std::lround(a.fitFloor * 100.0f),
				(int)std::lround(a.fitPlayers * 100.0f)) : TF("Floor match {0}%", (int)std::lround(a.fitFloor * 100.0f));
		else if (compact) fit = T("Choose a map above, then line it up here.");
		Note(col, fit.c_str());
	}
	{
		struct Row { const char* id; const char* label; float lo, hi; int dec; const char* unit; const char* tip; };
		const Row rows[4] = {
			{ "x", T("Move east"), -8192, 8192, 0, "u", T("Moves the demo along the new map's x axis, in game units.") },
			{ "y", T("Move north"), -8192, 8192, 0, "u", T("Moves the demo along the new map's y axis, in game units.") },
			{ "z", T("Move up"), -2048, 2048, 0, "u", T("Raises or lowers the demo on the new map. AUTO ALIGN sets it from the two floors.") },
			{ "yaw", T("Turn"), -180, 180, 1, CfgCam::kDegree, T("Turns the demo on the new map, in degrees. Positive turns it counter-clockwise seen from above.") },
		};
		for (int i = 0; i < 4; ++i) {
			float v = 0.0f;
			if (Slider(c, col, rows[i].id, rows[i].label, s.altDraft[i], rows[i].lo, rows[i].hi, rows[i].dec, rows[i].unit, rows[i].tip, picking, v)) {
				s.altDraft[i] = v;
				s.altDragging = true;
				s.altLastSend = ImGui::GetTime();
				SendAltDraft(c);
			}
		}
	}
	{
		const std::string autoLabel = a.autoRunning ? TF("Matching {0}%", (int)std::lround(a.autoProgress * 100.0f)) : std::string(T("Auto align"));
		const char* labels[3] = { autoLabel.c_str(), T("TURN \xE2\x88\x92" "90\xC2\xB0"), T("TURN +90\xC2\xB0") };
		// On the Map inspector card, PLAY ON is the sole Primary CTA; compact MapView has no PLAY ON beside it.
		const ButtonKind autoKind = a.autoRunning ? ButtonKind::Toggled : (compact ? ButtonKind::Primary : ButtonKind::Plain);
		const ButtonKind kinds[3] = { autoKind, ButtonKind::Plain, ButtonKind::Plain };
		const bool en[3] = { picking && !a.autoRunning, picking, picking };
		const char* tips[3] = { T("Finds where the demo's map fits on the new one, from both maps' floors and the paths the players walked. A remake of the same map lines up with no offset."),
			nullptr, nullptr };
		const int hit = ButtonRow(col, "tools", labels, 3, kinds, en, tips);
		if (hit == 0) Alt(c, "auto");
		else if (hit == 1) Alt(c, "turn -90");
		else if (hit == 2) Alt(c, "turn 90");
	}
}

// ================================================================================== LookScene.h

const char* LookSceneCardTitle(LookSceneCard card) {
	switch (card) {
	case LookSceneCard::Objects: return TX("Scene objects");
	case LookSceneCard::HeatMap: return TX("Round heat map");
	case LookSceneCard::Map: return TX("Map");
	}
	return "";
}

std::string LookSceneCardSummary(PanelCtx& c, LookSceneCard card) {
	switch (card) {
	case LookSceneCard::Objects: return ObjectsSummary(c.m.sceneObjects);
	case LookSceneCard::HeatMap: return HeatSummary(c.m.sceneObjects);
	case LookSceneCard::Map: return MapSummary(c.m.sceneObjects);
	}
	return std::string();
}

bool LookSceneCardSwitch(PanelCtx& c, LookSceneCard card, bool& on) {
	if (card != LookSceneCard::HeatMap) return false;
	on = c.m.sceneObjects.heat.on;
	return true;
}

void LookSceneCardSetOn(PanelCtx& c, LookSceneCard card, bool on) {
	if (card == LookSceneCard::HeatMap) HeatCmd(c, on ? "on" : "off");
}

void LookSceneHead(PanelCtx& c, LookSceneCard card, InspectorHead& h) {
	static std::string summary;
	summary = LookSceneCardSummary(c, card);
	if (card == LookSceneCard::HeatMap && c.m.sceneObjects.heat.on) summary = std::string(T("On")) + kDot + summary;
	h.caption = T("Look");
	h.title = T(LookSceneCardTitle(card));
	h.titleNote = nullptr;
	h.summary = summary.c_str();
}

float LookSceneHeadActionsWidth(PanelCtx&, LookSceneCard card) {
	const float gap = S(8.0f);
	switch (card) {
	case LookSceneCard::Objects: return ButtonWidth(T("+ Add"));
	case LookSceneCard::HeatMap: return ButtonWidth(T("Reset")) + gap + S(Metric::SwitchW) + S(6.0f);
	case LookSceneCard::Map: return ButtonWidth(T("Reset"));
	}
	return 0.0f;
}

void LookSceneHeadActions(PanelCtx& c, LookSceneCard card, const Rect& r) {
	const float gap = S(8.0f), h = S(Surf().controlH);
	const float y = r.Center().y - h * 0.5f;
	float x = r.max.x;
	if (card == LookSceneCard::Objects) {
		const char* add = T("+ Add");
		const float w = ButtonWidth(add);
		// Keep <=1 solid Primary CTA per page: + Add leads on Outliner; Library/Decals have their own Place CTA.
		const ButtonKind addKind = St().page == 0 ? ButtonKind::Primary : ButtonKind::Plain;
		if (Button("add", Rect(x - w, y, x, y + h), add, addKind)) OpenAddMenu(c, ImVec2(x - w, y + h + S(4.0f)));
		Tooltip(T("Adds a light or a camera ahead of the view and selects it. CS2 assets and your meshes come from the Library page."));
		return;
	}
	if (card == LookSceneCard::HeatMap) {
		const SO::HeatMap& hm = c.m.sceneObjects.heat;
		bool on = hm.on;
		const float w = S(Metric::SwitchW) + S(6.0f);
		if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) HeatCmd(c, on ? "on" : "off");
		Tooltip(T("Paints the floor red around the camera where players walked this round. Brighter means more players. Recordings never show it."));
		x -= w + gap;
		const bool heatDirty = hm.on || std::fabs(hm.radius - 1500.0f) > 0.5f || (!hm.teams.empty() && hm.teams != "all");
		const float rw = ButtonWidth(T("Reset"));
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, heatDirty)) {
			// Off, 1500 units around the camera, everyone's paths (RoundHeatmapMath.h's defaults).
			HeatCmd(c, "off");
			HeatCmd(c, "radius 1500");
			HeatCmd(c, "teams all");
		}
		return;
	}
	// MAP: the alignment on the map it plays on goes back to no offset (BACK TO ... is not a reset).
	SyncAltDraft(c);
	const State& s = St();
	const bool any = s.altDraft[0] != 0.0f || s.altDraft[1] != 0.0f || s.altDraft[2] != 0.0f || s.altDraft[3] != 0.0f;
	const float rw = ButtonWidth(T("Reset"));
	if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, any)) Alt(c, "reset");
}

void LookSceneInspector(PanelCtx& c, LookSceneCard card, Column& col) {
	switch (card) {
	case LookSceneCard::Objects: ObjectsInspector(c, col); break;
	case LookSceneCard::HeatMap: HeatMapInspector(c, col); break;
	case LookSceneCard::Map: MapInspector(c, col); break;
	}
}

void LookSceneStatus(PanelCtx& c, LookSceneCard card, StatusLine& s) {
	static std::string headline, detail;
	const SO& m = c.m.sceneObjects;
	s.mode = T("Look");
	s.badge = nullptr;
	s.headlineNote = nullptr;
	headline = T(LookSceneCardTitle(card));
	detail = LookSceneCardSummary(c, card);
	if (card == LookSceneCard::Objects) {
		if (m.brush.active) detail = TF("Painting {0}", m.brush.name.c_str());
		else if (!m.envMessage.empty()) detail = m.envMessage;
		else if (!m.propsMessage.empty()) detail = m.propsMessage;
	} else if (card == LookSceneCard::Map) {
		if (m.alt.building) s.badge = T("Preparing");
		if (!m.alt.error.empty()) detail = m.alt.error;
		else if (!m.alt.status.empty()) detail = m.alt.status;
	} else {
		std::string buf;
		if (const char* st = HeatStatus(m.heat, buf)) detail = st;
	}
	s.headline = headline.c_str();
	s.detail = detail.c_str();
}

int LookSceneShortcuts(PanelCtx&, LookSceneCard card, const Shortcut*& out) {
	static const Shortcut kObjects[] = {
		{ { "Del" }, 1, TX("Remove") },
		{ { "Ctrl", "D" }, 2, TX("Duplicate") },
		{ { "Ctrl", "C" }, 2, TX("Copy") },
		{ { "Ctrl", "V" }, 2, TX("Paste") },
	};
	if (card != LookSceneCard::Objects) {
		out = nullptr;
		return 0;
	}
	out = kObjects;
	return (int)(sizeof(kObjects) / sizeof(kObjects[0]));
}

void LookSceneOverlay(PanelCtx& c, const Rect& game) {
	State& s = St();
	const int frame = ImGui::GetFrameCount();
	// The cards draw before the overlay, so "this frame" is the frame they were seen on.
	const bool objects = frame - s.objectsFrame <= 1;
	if (MapViewShown(c)) MapViewOverlay(c, game);
	else {
		const SO& m = c.m.sceneObjects;
		const bool busy = m.placing || m.brush.active || s.grabbing || s.paintDown || m.editing != 0 || s.envDragLocal || s.decalGrabbing
			|| s.menuPending;
		ObjectsOverlay(c, game, objects || busy);
	}
	DrawPopups(c);
}

bool LookSceneEscape(PanelCtx& c) { return ViewEscape(c); }
void LookSceneLeave(PanelCtx& c) { ViewLeave(c); }

} // namespace Ui
} // namespace Filmmaker
