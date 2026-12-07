// Config › Look › Event FX: CS2's own particle effects spawned where a kill, a headshot, a grenade,
// the bomb or a timeline marker happens. Ported from Panorama/ConfigHudEventFxJs.h: the add row, the
// preset tiles, and the selected preset's settings, with the same `mirv_filmmaker eventfx` lines. The
// selected preset's rows stay on screen and are disabled while nothing is selected.

#include "LookUi.h"

namespace Filmmaker {
namespace Ui {
namespace Look {

namespace {

struct Item { const char* key; const char* name; };

const Item kTriggers[8] = {
	{ "kill", TX("Kill") }, { "headshot", TX("Headshot") }, { "flashbang", TX("Flashbang") }, { "hegrenade", TX("HE Grenade") },
	{ "smoke", TX("Smoke grenade") }, { "molotov", TX("Molotov") }, { "bomb", TX("Bomb explodes") }, { "marker", TX("Timeline marker") },
};
const Item kWhere[3] = { { "spot", TX("Where you placed it") }, { "event", TX("At the event") }, { "camera", TX("In front of camera") } };
// The effect catalog (kEffects in EventFxMath.h): same order and keys.
const Item kEffects[] = {
	{ "he", TX("HE grenade blast") }, { "he_dirt", TX("HE dirt blast") }, { "he_snow", TX("HE snow blast") },
	{ "he_indoor", TX("HE indoor blast") }, { "c4", TX("Bomb blast") }, { "c4_indoor", TX("Bomb indoor blast") },
	{ "c4_short", TX("Bomb short blast") }, { "heavy_charge", TX("Heavy charge") },
	{ "basic", TX("Small explosion") }, { "water", TX("Water blast") },
	{ "molotov", TX("Molotov burst") }, { "molotov_air", TX("Molotov air burst") }, { "incendiary", TX("Incendiary burst") },
	{ "falling_fire", TX("Falling fire") }, { "fire", TX("Fire") }, { "fire_large", TX("Large fire") },
	{ "blood", TX("Blood burst") }, { "blood_head", TX("Headshot blood") }, { "blood_mist", TX("Blood mist") },
	{ "blood_goop", TX("Blood goop") }, { "flash", TX("Flashbang burst") },
	{ "smoke_puff", TX("Smoke puff") }, { "debris", TX("Debris") }, { "ground_smoke", TX("Lingering smoke") },
	{ "fireworks", TX("Fireworks") }, { "fireworks_big", TX("Big fireworks") }, { "spark_shower", TX("Spark shower") },
};
constexpr int kEffectCount = (int)(sizeof(kEffects) / sizeof(kEffects[0]));
struct Step { float v; const char* text; const char* name; };
const Step kShakeSpeeds[5] = { { 0, "0", TX("Auto") }, { 4, "4", TX("Slow") }, { 8, "8", TX("Medium") }, { 14, "14", TX("Fast") }, { 20, "20", TX("Very fast") } };
const Step kShakeLengths[5] = { { 0, "0", TX("Auto") }, { 0.35f, "0.35", TX("Short") }, { 0.8f, "0.8", TX("Medium") }, { 1.5f, "1.5", TX("Long") }, { 2.5f, "2.5", TX("Very long") } };

const char* TriggerName(const std::string& key) {
	for (const Item& t : kTriggers)
		if (key == t.key) return T(t.name);
	return key.c_str();
}

int IndexOf(const Item* items, int n, const std::string& key, int fallback) {
	for (int i = 0; i < n; ++i)
		if (key == items[i].key) return i;
	return fallback;
}

int Nearest(const Step (&steps)[5], float v) {
	int best = 0;
	for (int i = 0; i < 5; ++i)
		if (std::fabs(steps[i].v - v) < std::fabs(steps[best].v - v)) best = i;
	return best;
}

void EvSet(PanelCtx& c, const LookModel::EventFx::Preset* p, const char* field, const char* value) {
	if (p) c.act.Run("mirv_filmmaker eventfx set %d %s %s", p->id, field, value);
}

// A dropdown in a cell with a narrow label column (Panorama's evNarrow). Returns the picked index.
int CellDropdown(const char* id, const Rect& cell, const char* label, const char* const* options, int n, int current, bool enabled,
	const char* tip = nullptr) {
	float lw = 0.0f;
	if (label && *label) {
		lw = std::max(S(70.0f), TextSize(FontRole::Body, label).x + S(8.0f));
		CfgCam::RowCaption(cell, label, enabled);
	}
	const int picked = Dropdown(id, Rect(cell.min.x + lw, cell.min.y, cell.max.x, cell.max.y), options, n, current, enabled);
	if (tip && *tip) Tooltip(T(tip));
	return picked;
}

// One preset tile: the name and its On/Off button over the event, the effect count and Test.
void PresetTile(PanelCtx& c, const Rect& r, const LookModel::EventFx::Preset& p, bool selected) {
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiID iid = ImGui::GetID("tile");
	ImGui::ItemAdd(ImRect(r.min, r.max), iid);
	bool hovered = false, held = false;
	const bool clicked = ImGui::ButtonBehavior(ImRect(r.min, r.max), iid, &hovered, &held, ImGuiButtonFlags_AllowOverlap);
	dl->AddRectFilled(r.min, r.max, selected ? Fade(Edge::Flare, 0.15f) : (hovered ? Wash(0x10) : Wash(0x08)), S(4.0f));
	dl->AddRect(r.min, r.max, selected ? Edge::Flare : Wash(0x14), S(4.0f), 0, 1.0f);
	const float pad = S(8.0f), h = S(22.0f);
	const Rect top(r.min.x + pad, r.min.y + S(5.0f), r.max.x - S(5.0f), r.min.y + S(5.0f) + h);
	const Rect bot(r.min.x + pad, r.max.y - S(5.0f) - h, r.max.x - S(5.0f), r.max.y - S(5.0f));
	const char* onText = p.enabled ? T("On") : T("Off");
	const float ow = ButtonWidth(onText);
	char buf[128];
	TextIn(dl, FontRole::BodyBold, Rect(top.min.x, top.min.y, top.max.x - ow - S(6.0f), top.max.y), selected ? Ink::Strong : Ink::Body,
		Ellipsize(FontRole::BodyBold, p.name.c_str(), top.W() - ow - S(6.0f), buf, sizeof(buf)), 0.0f);
	ImGui::SetNextItemAllowOverlap();
	if (Button("on", Rect(top.max.x - ow, top.min.y, top.max.x, top.max.y), onText, p.enabled ? ButtonKind::Primary : ButtonKind::Quiet))
		c.act.Run("mirv_filmmaker eventfx enable %d %d", p.id, p.enabled ? 0 : 1);
	int effects = 0;
	for (const std::string& e : p.effects) effects += e.empty() ? 0 : 1;
	const char* testText = Fmt("\xE2\x96\xB6 %s", T("Test"));
	const float tw = ButtonWidth(testText);
	const std::string info = std::string(TriggerName(p.trigger)) + "  \xC2\xB7  " + TN(effects, "{0} effect", "{0} effects");
	TextIn(dl, FontRole::Small, Rect(bot.min.x, bot.min.y, bot.max.x - tw - S(6.0f), bot.max.y), Edge::Flare,
		Ellipsize(FontRole::Small, info.c_str(), bot.W() - tw - S(6.0f), buf, sizeof(buf)), 0.0f);
	ImGui::SetNextItemAllowOverlap();
	if (Button("test", Rect(bot.max.x - tw, bot.min.y, bot.max.x, bot.max.y), testText, ButtonKind::Quiet))
		c.act.Run("mirv_filmmaker eventfx test %d", p.id);
	if (clicked && !ImGui::IsAnyItemActive()) c.act.Run("mirv_filmmaker eventfx select %d", p.id);
}

} // namespace

void EventFxCard(PanelCtx& c, Column& col) {
	const auto& ev = c.m.look.eventFx;

	// ---- adding: a template, placed where the crosshair points
	{
		std::vector<std::string> names;
		std::vector<const char*> ptrs;
		for (const auto& t : ev.templates) names.push_back(t.name + "  \xC2\xB7  " + TriggerName(t.trigger));
		for (const std::string& n : names) ptrs.push_back(n.c_str());
		const char* newText = Fmt("+ %s", T("New"));
		const float nw = ButtonWidth(newText);
		Rect row;
		const int pick = CfgCam::PickRow(col, "add", T("Add effect"), ptrs.data(), (int)ptrs.size(), -1, T(kChoose), true,
			TX("Places the effect where the crosshair points. It plays there when its event happens."), nw + S(6.0f), &row);
		if (pick >= 0) c.act.Run("mirv_filmmaker eventfx addfrom %d", ev.templates[pick].id);
		const float h = S(Surf().controlH);
		const float y = row.Center().y - h * 0.5f;
		if (Button("new", Rect(row.max.x - nw, y, row.max.x, y + h), newText, ButtonKind::Plain))
			c.act.Run("mirv_filmmaker eventfx addfrom 0");
	}

	// ---- the presets, two to a row
	col.Gap(4.0f);
	if (ev.presets.empty()) {
		Status(col, T("Nothing placed yet. Aim at a spot and pick an effect above."));
	} else {
		const float gap = S(8.0f);
		const float w = (col.Right() - col.Left() - gap) * 0.5f;
		ImGui::PushID("presets");
		for (size_t i = 0; i < ev.presets.size(); i += 2) {
			const Rect row = col.Row(54.0f);
			for (int k = 0; k < 2 && i + k < ev.presets.size(); ++k) {
				const auto& p = ev.presets[i + k];
				const float x = row.min.x + (w + gap) * (float)k;
				ImGui::PushID(p.id);
				PresetTile(c, Rect(x, row.min.y, x + w, row.max.y), p, p.id == ev.selected);
				ImGui::PopID();
			}
		}
		ImGui::PopID();
	}

	// ---- the selected preset
	const LookModel::EventFx::Preset* sel = c.m.look.SelectedEvent();
	const bool on = sel != nullptr;
	col.Gap(6.0f);
	{
		const Rect row = col.Row(Surf().controlH);
		const char* testText = Fmt("\xE2\x96\xB6 %s", T("Test"));
		const char* labels[4] = { testText, T("Go to"), T("Move here"), T("Delete") };
		const ButtonKind kinds[4] = { ButtonKind::Primary, ButtonKind::Plain, ButtonKind::Plain, ButtonKind::Danger };
		const bool enabled[4] = { on, on && sel->played, on && sel->where == "spot", on };
		static const char* const tips[4] = {
			TX("Plays it now in front of the camera. While the demo is paused, it plays for a moment and comes back."),
			TX("Moves the camera to look at where it plays."), TX("Moves it to where the crosshair points."), nullptr };
		float bw[4], total = 0.0f;
		for (int i = 0; i < 4; ++i) { bw[i] = ButtonWidth(labels[i]); total += bw[i]; }
		const float gap = S(4.0f);
		float x = row.max.x - total - gap * 3.0f;
		char buf[128];
		TextIn(ImGui::GetWindowDrawList(), FontRole::BodyBold, Rect(row.min.x, row.min.y, x - S(6.0f), row.max.y), on ? Ink::Strong : Ink::Faint,
			on ? Ellipsize(FontRole::BodyBold, sel->name.c_str(), x - S(6.0f) - row.min.x, buf, sizeof(buf)) : "", 0.0f);
		for (int i = 0; i < 4; ++i) {
			ImGui::PushID(i);
			if (Button("act", Rect(x, row.min.y, x + bw[i], row.max.y), labels[i], kinds[i], enabled[i]) && on) {
				if (i == 0) c.act.Run("mirv_filmmaker eventfx test %d", sel->id);
				else if (i == 1) c.act.Run("mirv_filmmaker eventfx goto %d", sel->id);
				else if (i == 2) c.act.Run("mirv_filmmaker eventfx set %d spot here", sel->id);
				else c.act.Run("mirv_filmmaker eventfx remove %d", sel->id);
			}
			if (tips[i]) Tooltip(T(tips[i]));
			ImGui::PopID();
			x += bw[i] + gap;
		}
	}
	{
		const Rect row = col.Row();
		const float gap = S(8.0f);
		const float w = (row.W() - gap) * 0.5f;
		const char* trig[8];
		for (int i = 0; i < 8; ++i) trig[i] = T(kTriggers[i].name);
		const int t = CellDropdown("trigger", Rect(row.min.x, row.min.y, row.min.x + w, row.max.y), T("Plays on"), trig, 8,
			on ? IndexOf(kTriggers, 8, sel->trigger.empty() ? "kill" : sel->trigger, 0) : -1, on);
		if (t >= 0) EvSet(c, sel, "trigger", kTriggers[t].key);
		const char* where[3];
		for (int i = 0; i < 3; ++i) where[i] = T(kWhere[i].name);
		const int wi = CellDropdown("where", Rect(row.min.x + w + gap, row.min.y, row.max.x, row.max.y), T("Place"), where, 3,
			on ? IndexOf(kWhere, 3, sel->where.empty() ? "event" : sel->where, 1) : -1, on,
			TX("Where you placed it: the spot you aimed at (Move here changes it). At the event: where the grenade went off, the player who died, the bomb."));
		if (wi >= 0) EvSet(c, sel, "where", kWhere[wi].key);
	}
	SubHead(col, T("Effects"));
	{
		const Rect row = col.Row();
		const float gap = S(8.0f);
		const float w = (row.W() - gap * 2.0f) / 3.0f;
		for (int e = 0; e < 3; ++e) {
			// The chosen effect heads its list, then None, then the rest in catalog order.
			const std::string key = on ? sel->effects[e] : std::string();
			const char* names[kEffectCount + 1];
			const char* keys[kEffectCount + 1];
			int n = 0, chosen = -1;
			for (int i = 0; i < kEffectCount; ++i)
				if (key == kEffects[i].key) chosen = i;
			if (chosen >= 0) { names[n] = T(kEffects[chosen].name); keys[n++] = kEffects[chosen].key; }
			names[n] = T("None"); keys[n++] = "-";
			for (int i = 0; i < kEffectCount; ++i)
				if (i != chosen) { names[n] = T(kEffects[i].name); keys[n++] = kEffects[i].key; }
			const float x = row.min.x + (w + gap) * (float)e;
			ImGui::PushID(e);
			const int pick = CellDropdown("fx", Rect(x, row.min.y, x + w, row.max.y), nullptr, names, n, on ? 0 : -1, on);
			ImGui::PopID();
			if (pick >= 0) EvSet(c, sel, Fmt("effect%d", e), keys[pick]);
		}
	}
	struct Slide { const char* id; const char* field; Def d; float cur; };
	const Slide slides[5] = {
		{ "lift", "lift", { -1, TX("Height"), -100, 300, 0, "u", false, TX("Raises the effect above the point it plays at.") }, on ? sel->lift : 0.0f },
		{ "delay", "delay", { -1, TX("Delay"), 0, 5, 2, "s", false, TX("Waits this long after the event.") }, on ? sel->delay : 0.0f },
		{ "copies", "copies", { -1, TX("Copies"), 1, 6, 0, "", false, TX("More of the same effect, scattered around the point.") }, on ? (float)sel->copies : 1.0f },
		{ "spread", "spread", { -1, TX("Spread"), 0, 600, 0, "u", false, TX("How far apart the copies land.") }, on ? sel->spread : 0.0f },
		{ "life", "life", { -1, TX("Keep for"), 0, 30, 1, "s", true,
			TX("How long the effects stay before they are removed. 0 uses each effect's own length.") }, on ? sel->life : 0.0f },
	};
	for (const Slide& sl : slides) {
		// Keep for reads Auto at 0 (Panorama's format for it), not Off.
		if (sl.d.offAtZero && sl.cur <= 0.0f) {
			SliderSpec spec;
			spec.min = sl.d.min;
			spec.max = sl.d.max;
			spec.step = CfgCam::StepOf(sl.d.decimals);
			float v = sl.cur;
			if (SliderRow(sl.id, col, T(sl.d.label), v, spec, T("Auto"), on)) EvSet(c, sel, sl.field, NumQ(v, sl.d.decimals));
			Tooltip(T(sl.d.tip));
			continue;
		}
		float v = 0.0f;
		if (ValueRow(col, sl.id, sl.d, sl.cur, v, on)) EvSet(c, sel, sl.field, NumQ(v, sl.d.decimals));
	}
	{
		const Def d = { -1, TX("Camera shake"), 0, 100, 0, "%", true, TX("Shakes the camera, less the farther it is from the effect. 0 is off.") };
		float v = 0.0f;
		if (ValueRow(col, "shake", d, on ? std::round(sel->shake * 100.0f) : 0.0f, v, on)) EvSet(c, sel, "shake", Fmt("%.2f", (double)(v / 100.0f)));
	}
	{
		const Rect row = col.Row();
		const float gap = S(8.0f);
		const float w = (row.W() - gap) * 0.5f;
		const char* speeds[5];
		const char* lengths[5];
		for (int i = 0; i < 5; ++i) { speeds[i] = T(kShakeSpeeds[i].name); lengths[i] = T(kShakeLengths[i].name); }
		const int sp = CellDropdown("shakespeed", Rect(row.min.x, row.min.y, row.min.x + w, row.max.y), T("Speed"), speeds, 5,
			on ? Nearest(kShakeSpeeds, sel->shakeSpeed) : -1, on, TX("How fast the camera swings. Auto: slower for a light shake, quicker for a hard one."));
		if (sp >= 0) EvSet(c, sel, "shakeSpeed", kShakeSpeeds[sp].text);
		const int ln = CellDropdown("shakelength", Rect(row.min.x + w + gap, row.min.y, row.max.x, row.max.y), T("Length"), lengths, 5,
			on ? Nearest(kShakeLengths, sel->shakeLength) : -1, on, TX("How long the shake lasts. Auto: shorter for a light shake, longer for a hard one."));
		if (ln >= 0) EvSet(c, sel, "shakeLength", kShakeLengths[ln].text);
	}
	{
		const Rect row = col.Row();
		const float gap = S(8.0f);
		const float w = (row.W() - gap) * 0.5f;
		const Rect left(row.min.x, row.min.y, row.min.x + w, row.max.y);
		CfgCam::RowCaption(left, T("Light burst"), on);
		bool burst = on && sel->lightBurst;
		if (Switch("burst", left, burst, on) && on) EvSet(c, sel, "lightBurst", sel->lightBurst ? "0" : "1");
		Tooltip(T("A real CS2 light flashes where the effect plays."));
		const char* styles[2] = { T("Warm blast"), T("White flash") };
		const int st = CellDropdown("lightstyle", Rect(row.min.x + w + gap, row.min.y, row.max.x, row.max.y), T("Light colour"), styles, 2,
			on ? (sel->lightFlash ? 1 : 0) : -1, on);
		if (st >= 0) EvSet(c, sel, "lightFlash", st ? "1" : "0");
	}
}

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
