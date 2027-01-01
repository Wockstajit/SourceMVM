// Render: the PASSES matrix and its live view, the GAME HUD, the PER-PLAYER MATTE and KEYING & DEPTH
// groups. The commands are `render pass ...` and `render player ...` (Render/RenderCommand.cpp,
// Render/RenderPlayerMatte.cpp); Docs/features/filmmaker_render_passes.md owns what each does.
//
// A pass is an output type (beauty, depth, normal, key, matte) of a visibility group (everything, world
// and players, ...). Every pass of a frame is rendered from the same moment of the demo, so the outputs
// line up frame for frame.

#include "RenderCommon.h"

#include "../UiFonts.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

namespace {

ImDrawList* DL() { return ImGui::GetWindowDrawList(); }

// "<type> <elements>": the preview command's own arguments, and the key a pass is found by.
std::string PassKey(int type, int element) {
	return std::string(PassTypeToken(type)) + " " + PassElementToken(element);
}

// The pass the camera view shows right now ("" when View is off).
std::string LiveKey(const RenderModel::Passes& p, bool viewOn) {
	if (!viewOn) return std::string();
	return p.PreviewIsScene() ? std::string("beauty all") : p.previewType + " " + p.previewElements;
}

// The first enabled pass in grid order, so turning View on always shows something.
bool FirstViewable(const RenderModel::Passes& p, int& type, int& element) {
	for (int e = 0; e < kPassElements; ++e)
		for (int t = 0; t < kPassTypes; ++t)
			if (p.Has(PassTypeToken(t), PassElementToken(e))) {
				type = t;
				element = e;
				return true;
			}
	return false;
}

bool AnyOfType(const RenderModel::Passes& p, const char* type) {
	for (const RenderModel::Pass& q : p.list)
		if (q.type == type) return true;
	return false;
}

// Applies a target pass set via diff-toggle commands so both CS2 and UiMockupNative RenderStandin
// stay 100% in sync without relying on extra console subcommands.
struct PassPresetTarget { int type; int element; };
bool MatchesPreset(const RenderModel::Passes& p, const PassPresetTarget* targets, int n) {
	if ((int)p.list.size() != n) return false;
	for (int i = 0; i < n; ++i)
		if (!p.Has(PassTypeToken(targets[i].type), PassElementToken(targets[i].element))) return false;
	return true;
}

void ApplyPassPreset(PanelCtx& c, const RenderModel::Passes& p, const PassPresetTarget* targets, int n) {
	auto wanted = [&](int t, int e) {
		for (int i = 0; i < n; ++i)
			if (targets[i].type == t && targets[i].element == e) return true;
		return false;
	};
	for (int e = 0; e < kPassElements; ++e)
		for (int t = 0; t < kPassTypes; ++t) {
			if (!PassAllowed(t, e)) continue;
			const bool has = p.Has(PassTypeToken(t), PassElementToken(e));
			const bool want = wanted(t, e);
			if (has != want)
				c.act.Run("mirv_filmmaker render pass toggle %s %s", PassTypeToken(t), PassElementToken(e));
		}
}

void DrawPassMatrix(PanelCtx& c, Column& col, const RenderModel::Passes& p, const std::string& live,
	const int* types, int nTypes, int elemStart, int elemEnd) {
	const float width = col.Right() - col.Left();
	float nameW = 0.0f;
	for (int e = 0; e < kPassElements; ++e) nameW = std::max(nameW, TextSize(FontRole::BodyStrong, PassElementLabel(e)).x);
	nameW += S(10.0f);
	const float cw = std::min(S(64.0f), (width - nameW) / (float)nTypes);
	{
		const Rect head = col.Take(16.0f);
		const float capH = TextSize(FontRole::Tiny, "A").y;
		for (int k = 0; k < nTypes; ++k) {
			const int t = types[k];
			char up[96];
			ToUpper(PassTypeLabel(t), up, sizeof(up));
			const float tw = CaptionWidth(up, 0.6f, FontRole::Tiny);
			const float cx = head.max.x - cw * (float)(nTypes - k) + cw * 0.5f;
			Caption(DL(), ImVec2(cx - tw * 0.5f, head.Center().y - capH * 0.5f), Ink::Muted, PassTypeLabel(t), 0.6f, FontRole::Tiny);
		}
		col.Gap(2.0f);
	}
	for (int e = elemStart; e < elemEnd; ++e) {
		const Rect row = col.Row(30.0f);
		bool anyOn = false;
		for (int k = 0; k < nTypes; ++k) anyOn = anyOn || p.Has(PassTypeToken(types[k]), PassElementToken(e));
		if (anyOn) DL()->AddRectFilled(row.min, row.max, Surf().card, S(Surf().controlRadius));
		const Rect labelR(row.min.x + S(6.0f), row.min.y, row.min.x + nameW, row.max.y);
		TextIn(DL(), FontRole::BodyStrong, labelR, anyOn ? Ink::Strong : Ink::Soft, PassElementLabel(e), 0.0f);
		if (ImGui::IsMouseHoveringRect(labelR.min, labelR.max))
			ImGui::SetTooltip("%s", PassElementDesc(e));
		for (int k = 0; k < nTypes; ++k) {
			const int t = types[k];
			if (!PassAllowed(t, e)) continue;
			const float x1 = row.max.x - cw * (float)(nTypes - 1 - k);
			const Rect cell(x1 - cw + S(2.0f), row.min.y + S(2.0f), x1 - S(2.0f), row.max.y - S(2.0f));
			const bool on = p.Has(PassTypeToken(t), PassElementToken(e));
			ImGui::PushID(e * 8 + t);
			if (CheckCell("cell", cell, on, on && PassKey(t, e) == live))
				c.act.Run("mirv_filmmaker render pass toggle %s %s", PassTypeToken(t), PassElementToken(e));
			Tooltip(TF("{0} of {1}: {2}", PassTypeLabel(t), LowerAscii(PassElementLabel(e)), PassElementDesc(e)));
			ImGui::PopID();
		}
	}
}

} // namespace

// ------------------------------------------------------------------------------------------- PASSES

void PassesGroup(PanelCtx& c, Column& col, Local& local) {
	const RenderModel::Passes& p = c.m.render.pass;
	const int count = (int)p.list.size();
	const char* summary = count == 0 ? T("none") : Plural(count, "{0} output", "{0} outputs");
	if (!Group(c, col, "render.passes", T("PASSES"), true, summary)) return;

	// View: shows one of the enabled passes live in the camera view, its type as well as its visibility
	// group, so Normal of World only is the normals of the map. Off is the camera view back to the full
	// scene. A preview other than the scene means View is on, whoever set it.
	const bool scene = p.PreviewIsScene();
	if (!scene) local.viewOn = true;
	bool view = local.viewOn;
	if (SwitchRow("view", col, T("View"), view, view ? T("Viewing live") : nullptr)) {
		local.viewOn = view;
		if (!view) {
			if (!scene) c.act.Run("mirv_filmmaker render pass preview off");
		} else {
			int t = 0, e = 0;
			if (FirstViewable(p, t, e) && scene)
				c.act.Run("mirv_filmmaker render pass preview %s %s", PassTypeToken(t), PassElementToken(e));
		}
	}
	Tooltip(T("Show a pass live in the camera view."));

	// The strip lists exactly the passes the job renders, in grid order. A chip shows that pass live.
	SubCaption(col, T("LIVE IN CAMERA"));
	const std::string live = LiveKey(p, local.viewOn);
	if (count == 0) {
		NoteRow(col, T("Turn on a pass to view it live."), Ink::Muted);
	} else {
		float x = col.Left();
		Rect row = col.Take(24.0f);
		int n = 0;
		for (int e = 0; e < kPassElements; ++e)
			for (int t = 0; t < kPassTypes; ++t) {
				if (!p.Has(PassTypeToken(t), PassElementToken(e))) continue;
				const char* label = Fmt("%s \xC2\xB7 %s", PassTypeLabel(t), PassElementLabel(e));
				const float w = ChipWidth(label, false);
				if (x + w > col.Right() && x > col.Left()) {
					col.Gap(4.0f);
					row = col.Take(24.0f);
					x = col.Left();
				}
				const std::string key = PassKey(t, e);
				ImGui::PushID(n++);
				if (Chip("liveChip", Rect(x, row.min.y, x + w, row.max.y), label, key == live, local.viewOn))
					c.act.Run("mirv_filmmaker render pass preview %s", key.c_str());
				std::string tip = TF("Show {0} in the camera view.", label);
				if (e == 5) tip += std::string(" ") + T("The render also keeps the muzzle flash, which the live view leaves out.");
				Tooltip(Fmt("%s", tip.c_str()));
				ImGui::PopID();
				x += w + S(6.0f);
			}
		col.Gap(Metric::RowGap + 2.0f);
	}

	// Quick 1-click pass presets (diff-toggled cleanly across CS2 & mockup).
	{
		static const PassPresetTarget kBeautyOnly[] = { { 0, 0 } };
		static const PassPresetTarget kBeautyDepth[] = { { 0, 0 }, { 1, 2 } };
		static const PassPresetTarget kBeautyKey[] = { { 0, 1 }, { 3, 5 }, { 1, 0 } };
		const char* labels[3] = {
			T("Beauty"),
			Fmt("%s + %s", T("Beauty"), T("Depth")),
			Fmt("%s + %s", T("Beauty"), Td(TX("Key##chroma key pass"))),
		};
		const int cur = MatchesPreset(p, kBeautyOnly, 1) ? 0
			: (MatchesPreset(p, kBeautyDepth, 2) ? 1
				: (MatchesPreset(p, kBeautyKey, 3) ? 2 : -1));
		const int hit = OptionChips("presets", col, T("Presets"), labels, 3, cur);
		if (hit == 0) ApplyPassPreset(c, p, kBeautyOnly, 1);
		else if (hit == 1) ApplyPassPreset(c, p, kBeautyDepth, 2);
		else if (hit == 2) ApplyPassPreset(c, p, kBeautyKey, 3);
	}

	// Tier 1 (always open): Standard scene plates (Beauty, Depth, Normal — 3 wide breathable columns).
	static const int kStandardTypes[3] = { 0, 1, 2 };
	DrawPassMatrix(c, col, p, live, kStandardTypes, 3, 0, 3);

	// Tier 2 (progressive disclosure): Advanced isolation plates (Players only, Selected player, Gun only)
	// with live active-count summary; auto-opens if any isolation pass is already enabled.
	int isoCount = 0;
	bool selectedPlayerOn = false;
	for (const RenderModel::Pass& q : p.list) {
		if (q.elements == "players" || q.elements == "player" || q.elements == "gun") ++isoCount;
		if (q.elements == "player") selectedPlayerOn = true;
	}
	if (!local.passesIsoTouched && isoCount > 0) local.passesIsoOpen = true;
	const char* isoSummary = isoCount > 0 ? Plural(isoCount, "{0} output", "{0} outputs") : T("Off");
	if (SectionHeader("passes.iso", col, T("Isolate"), local.passesIsoOpen, isoSummary))
		local.passesIsoTouched = true;
	if (local.passesIsoOpen) {
		static const int kIsoTypes[4] = { 1, 2, 3, 4 };
		DrawPassMatrix(c, col, p, live, kIsoTypes, 4, 3, kPassElements);
		if (selectedPlayerOn && !c.m.render.MattePicked()) {
			if (NoticeBanner("passes.pick", col, NoticeTone::Warn, T("None picked"), PassElementDesc(4),
				T("Matte"), ButtonKind::Plain))
				ShowGroup(c, "render.matte");
		}
	}

	if (count == 0) {
		NoteRow(col, T("Nothing to render \xE2\x80\x94 turn on at least one pass."), Ink::Danger);
	} else {
		const char* line = Fmt("%s \xC2\xB7 %s", Plural(count, "{0} output", "{0} outputs"),
			Plural(p.rendersPerFrame, "{0} render per frame", "{0} renders per frame"));
		NoteRow(col, line, Ink::Muted);
	}
}

// ---------------------------------------------------------------------------------------- GAME HUD

void HudGroup(PanelCtx& c, Column& col) {
	const RenderModel::Passes& p = c.m.render.pass;
	const int hud = std::clamp(p.hud, 0, 2);
	const char* titles[3] = { T("No HUD"), T("In-game"), T("Full HUD") };
	const char* subs[3] = { T("Clean plate \xE2\x80\x94 nothing but the world."), T("The player's own HUD and crosshair."),
		T("Scoreboard and killfeed included.") };
	static const char* const tokens[3] = { "none", "game", "full" };
	if (!Group(c, col, "render.hud", T("GAME HUD"), false, titles[hud])) return;
	NoteRow(col, T("Beauty \xC2\xB7 Everything"), Ink::Faint);
	for (int i = 0; i < 3; ++i) {
		ImGui::PushID(i);
		if (RadioRow("hud", col, titles[i], subs[i], i == hud, false)) c.act.Run("mirv_filmmaker render pass hud %s", tokens[i]);
		Tooltip(TF("Game HUD in the Beauty \xC2\xB7 Everything pass: {0}.", titles[i]));
		ImGui::PopID();
	}
}

// ------------------------------------------------------------------------------------ PER-PLAYER MATTE

void MatteGroup(PanelCtx& c, Column& col) {
	const RenderModel& r = c.m.render;
	const bool picked = r.MattePicked();
	if (!Group(c, col, "render.matte", T("PER-PLAYER MATTE"), false, picked ? r.matteName.c_str() : T("None picked"))) return;

	// Pick one specific player of the demo for isolated passes, matte exports, the live highlight and
	// Effect Nodes player-matte targeting.
	Readout(col, T("Picked player"), picked ? r.matteName.c_str() : T("None picked"), picked ? Ink::Warn : Ink::Faint);
	{
		const Rect row = col.Row(Surf().controlH);
		const float gap = S(6.0f);
		const float w = (row.W() - gap) * 0.5f;
		if (Button("spectated", Rect(row.min.x, row.min.y, row.min.x + w, row.max.y), T("Use Spectated"), ButtonKind::Plain,
			r.avail.spectating))
			c.act.Run("mirv_filmmaker render player spectated");
		Tooltip(T("Pick whichever player the camera is currently spectating."));
		if (Button("clear", Rect(row.max.x - w, row.min.y, row.max.x, row.max.y), T("Clear"), ButtonKind::Quiet, picked))
			c.act.Run("mirv_filmmaker render player clear");
		Tooltip(T("Clear the picked player target."));
	}

	// One row of five per team, T then CT (anyone else after), each chip an equal fifth, so the roster
	// reads as the two teams. A dead player stays clickable, only dimmed.
	if (r.mattePlayers.empty()) {
		NoteRow(col, T("Load a demo with players to pick an isolated player matte."), Ink::Muted);
	} else {
		const float gap = S(6.0f);
		const float w = (col.Right() - col.Left() - gap * 4.0f) / 5.0f;
		for (int team = 0; team < 3; ++team) {
			std::vector<const RenderModel::MattePlayer*> group;
			for (const RenderModel::MattePlayer& pl : r.mattePlayers)
				if ((pl.team == 2 ? 0 : pl.team == 3 ? 1 : 2) == team) group.push_back(&pl);
			for (size_t i = 0; i < group.size(); i += 5) {
				const Rect row = col.Row(28.0f);
				for (size_t k = 0; k < 5 && i + k < group.size(); ++k) {
					const RenderModel::MattePlayer& pl = *group[i + k];
					const float x = row.min.x + (w + gap) * (float)k;
					ImGui::PushID(pl.controller);
					if (Chip("player", Rect(x, row.min.y, x + w, row.max.y), pl.name.c_str(), pl.controller == r.matteController, true,
						TeamInk(pl.team, pl.alive), true))
						c.act.Run("mirv_filmmaker render player pick %d", pl.controller);
					Tooltip(TF("Isolate {0} for Selected player passes, live highlight, and Effect Nodes.", pl.name.c_str()));
					ImGui::PopID();
				}
			}
		}
	}

	// Live spotlight: dims and desaturates the rest of the shot while the picked player keeps full colour.
	bool hl = r.matteHighlight;
	if (SwitchRow("highlight", col, T("Highlight picked player in scene"), hl))
		c.act.Run("mirv_filmmaker render player highlight %s", hl ? "on" : "off");
	Tooltip(T("Dims and desaturates the rest of the shot, keeping the picked player in full colour."));
	struct Strength { const char* id; const char* label; const char* sub; float value; const char* tip; };
	const Strength strengths[3] = {
		{ "dim", T("Dim world"), "dim", r.matteDim, nullptr },
		{ "desat", T("Desaturate world"), "desat", r.matteDesat, nullptr },
		{ "outline", T("Edge outline"), "outline", r.matteOutline, T("Strength of the highlight rim drawn around the picked player silhouette.") },
	};
	for (const Strength& s : strengths) {
		float v = s.value * 100.0f;
		SliderSpec spec;
		spec.min = 0.0f; spec.max = 100.0f; spec.step = 1.0f;
		if (SliderRow(s.id, col, s.label, v, spec, Fmt("%d%%", (int)std::lround(v)), hl))
			c.act.Run("mirv_filmmaker render player highlight %s %.3f", s.sub, v / 100.0f);
		if (s.tip) Tooltip(s.tip);
	}

	{
		const Rect row = col.Row(Surf().controlH);
		const float gap = S(6.0f);
		const float w = (row.W() - gap) * 0.5f;
		const bool viewingMatte = r.pass.previewType == "matte" && r.pass.previewElements == "player";
		const bool viewingKey = r.pass.previewType == "key" && r.pass.previewElements == "player";
		// Auto-enable the pass when off so live preview never fails silently in RenderCommand.cpp.
		if (Button("viewMatte", Rect(row.min.x, row.min.y, row.min.x + w, row.max.y), T("View Matte Live"),
			viewingMatte ? ButtonKind::Toggled : ButtonKind::Plain, picked)) {
			if (viewingMatte) {
				c.act.Run("mirv_filmmaker render pass preview off");
			} else {
				if (!r.pass.Has("matte", "player")) c.act.Run("mirv_filmmaker render pass toggle matte player");
				c.act.Run("mirv_filmmaker render pass preview matte player");
			}
		}
		Tooltip(T("Preview the picked player white-on-black alpha matte live in the camera view."));
		if (Button("viewKey", Rect(row.max.x - w, row.min.y, row.max.x, row.max.y), T("View Key Live"),
			viewingKey ? ButtonKind::Toggled : ButtonKind::Plain, picked)) {
			if (viewingKey) {
				c.act.Run("mirv_filmmaker render pass preview off");
			} else {
				if (!r.pass.Has("key", "player")) c.act.Run("mirv_filmmaker render pass toggle key player");
				c.act.Run("mirv_filmmaker render pass preview key player");
			}
		}
		Tooltip(T("Preview the picked player isolated over the background key colour."));
	}
}

// ------------------------------------------------------------------------------------ KEYING & DEPTH

void KeyingGroup(PanelCtx& c, Column& col) {
	const RenderModel::Passes& p = c.m.render.pass;
	if (!Group(c, col, "render.keying", T("KEYING & DEPTH"), false)) return;

	// Each half is greyed until a pass that uses it is on.
	const bool keyUsed = p.Has("key", "players") || p.Has("key", "player") || p.Has("key", "gun") || p.keySky;
	SubCaption(col, T("BACKGROUND COLOUR"));
	struct KeyColour { const char* name; int rgb[3]; const char* tip; };
	const KeyColour keys[4] = {
		{ T("Green"), { 0, 255, 0 }, T("Fill the background of Players only and Gun only with green.") },
		{ T("Blue"), { 0, 0, 255 }, T("Fill the background of Players only and Gun only with blue.") },
		{ T("Magenta"), { 255, 0, 255 }, T("Fill the background of Players only and Gun only with magenta.") },
		{ T("Black"), { 0, 0, 0 }, T("Fill the background of Players only and Gun only with black.") },
	};
	for (int i = 0; i < 4; i += 2) {
		const Rect row = col.Row(Surf().controlH);
		const float gap = S(6.0f);
		const float w = (row.W() - gap) * 0.5f;
		for (int k = 0; k < 2; ++k) {
			const KeyColour& kc = keys[i + k];
			const bool on = kc.rgb[0] == p.key[0] && kc.rgb[1] == p.key[1] && kc.rgb[2] == p.key[2];
			const float x = row.min.x + (w + gap) * (float)k;
			ImGui::PushID(i + k);
			if (Swatch("key", Rect(x, row.min.y, x + w, row.max.y), IM_COL32(kc.rgb[0], kc.rgb[1], kc.rgb[2], 255), kc.name, on, keyUsed))
				c.act.Run("mirv_filmmaker render pass key %d %d %d", kc.rgb[0], kc.rgb[1], kc.rgb[2]);
			Tooltip(kc.tip);
			ImGui::PopID();
		}
	}
	NoteRow(col, keyUsed ? (p.keySky ? T("The background of the Key passes and the colour of the sky.") : T("The background of the Key passes."))
		: T("Turn on Key for Players only or Gun only, or Green-screen sky, to use this."), keyUsed ? Ink::Muted : Ink::Faint);

	// The sky in the background colour in every pass, to key it out and put another in.
	bool sky = p.keySky;
	if (SwitchRow("sky", col, T("Green-screen sky"), sky)) c.act.Run("mirv_filmmaker render pass keysky %d", sky ? 1 : 0);
	Tooltip(T("Paints the sky and clouds in the background colour, in every pass and live while Render is open, so you can key in another sky."));

	SubCaption(col, T("DEPTH RANGE"));
	const bool depthUsed = AnyOfType(p, "depth");
	float nearV = p.depthNear, farV = p.depthFar;
	SliderSpec nearSpec;
	nearSpec.min = 0.0f; nearSpec.max = 1024.0f; nearSpec.step = 1.0f;
	nearSpec.hasDefault = true; nearSpec.defaultValue = 8.0f;
	if (SliderRow("near", col, T("Near"), nearV, nearSpec, Fmt("%du", (int)std::lround(nearV)), depthUsed)) {
		const int maxNear = std::max(0, (int)std::lround(p.depthFar) - 1);
		const int n = std::clamp((int)std::lround(nearV), 0, maxNear);
		c.act.Run("mirv_filmmaker render pass depth %d %d", n, (int)std::lround(p.depthFar));
	}
	Tooltip(T("Units from the camera that render white."));
	SliderSpec farSpec;
	farSpec.min = 64.0f; farSpec.max = 16384.0f; farSpec.step = 1.0f; farSpec.power = 2.0f;
	farSpec.hasDefault = true; farSpec.defaultValue = 4096.0f;
	if (SliderRow("far", col, T("Far"), farV, farSpec, Fmt("%du", (int)std::lround(farV)), depthUsed)) {
		const int minFar = std::max(64, (int)std::lround(p.depthNear) + 1);
		const int f = std::max(minFar, (int)std::lround(farV));
		c.act.Run("mirv_filmmaker render pass depth %d %d", (int)std::lround(p.depthNear), f);
	}
	Tooltip(T("Units from the camera that render black."));
	NoteRow(col, depthUsed ? T("White at near, black at far. Normals are view space.") : T("Turn on a Depth pass to use this."),
		depthUsed ? Ink::Muted : Ink::Faint);
}

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
