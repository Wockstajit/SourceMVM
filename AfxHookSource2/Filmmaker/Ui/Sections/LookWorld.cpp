// Config › Look: CS2's own sun, exposure, skybox and clouds -- the cards that drive values the game
// already has, beside the Environment's added renderer. Ported from Panorama/ConfigHudLightingTabJs.h
// (SUN & EXPOSURE) and ConfigHudWeatherSkyTabJs.h (SKYBOX & CLOUDS): the same rows, ranges and console
// lines. The Skybox & clouds card's pages (Skybox, Orientation with the sky tint, Clouds) are groups.
// The skybox tiles show the sky's own panorama: the host reads it from the sky's material and texture
// (UiDraw.h RequestImage, "sky:<material>").

#include "LookUi.h"

#include <imgui_internal.h>

namespace Filmmaker {
namespace Ui {
namespace Look {

namespace {

// The exposure presets: each pins the tonemapper to a set exposure.
struct Tod { const char* name; float exposure; };
const Tod kTod[6] = { { TX("Dawn"), 0.55f }, { TX("Day"), 1.00f }, { TX("Golden"), 0.85f }, { TX("Dusk"), 0.35f }, { TX("Night"), 0.10f }, { TX("Moonlit"), 0.22f } };

int MatchedTod(const M& m) {
	if (!(m.exposurePinned > 0.0f)) return -1;
	for (int i = 0; i < 6; ++i)
		if (std::fabs(kTod[i].exposure - m.exposurePinned) < 0.005f) return i;
	return -1;
}

// The sun tints (LIGHT_TINTS) and the sky tints (SKY_TINTS): the same chips; the sun's Default is
// white, the sky's Default is no tint at all.
const Tint kLightTints[9] = {
	{ "default", 0xffffff, TX("Default") }, { "warm", 0xffb277, TX("warm") }, { "gold", 0xffd27a, TX("gold") }, { "rose", 0xff9aa8, TX("rose") },
	{ "cool", 0x9ec6ff, TX("cool") }, { "teal", 0x7fd8d0, TX("teal") }, { "violet", 0xb79aff, TX("violet") }, { "ember", 0xff8a5c, TX("ember") },
	{ "ash", 0x9aa3ad, TX("ash") },
};
const Tint* const kSkyTints = kLightTints;
const Tint kCloudTints[9] = {
	{ "default", 0, TX("Default") }, { "ember", 0xe6663c, TX("ember") }, { "gold", 0xf0c060, TX("gold") }, { "rose", 0xef8fa6, TX("rose") },
	{ "storm", 0x63707e, TX("storm") }, { "ink", 0x2e3742, TX("ink") }, { "cool", 0x8fb6e6, TX("cool") }, { "violet", 0xb79aff, TX("violet") },
	{ "white", 0xffffff, TX("white") },
};

int R(uint32_t rgb) { return (int)((rgb >> 16) & 0xff); }
int G(uint32_t rgb) { return (int)((rgb >> 8) & 0xff); }
int B(uint32_t rgb) { return (int)(rgb & 0xff); }
bool Same(uint32_t rgb, const int c[3]) { return R(rgb) == c[0] && G(rgb) == c[1] && B(rgb) == c[2]; }

// The sun tint the engine holds: a named chip, or Custom (9).
int SunTintIndex(const M& m) {
	for (int i = 0; i < 9; ++i)
		if (Same(kLightTints[i].rgb, m.lightRgb)) return i;
	return 9;
}

// What the sky tint chips show: the engine's tint when it is known, else what this panel last sent.
int SkyTintIndex(const M& m) {
	Session& s = Local();
	if (m.hasWorld) {
		int key = m.skyTinted ? kSkyTintCustom : 0;
		if (m.skyTinted)
			for (int j = 1; j < 9; ++j)
				if (Same(kSkyTints[j].rgb, m.skyColor)) { key = j; break; }
		s.skyTintActive = key;
		s.skyTintBrightness = (float)m.skyColor[3];
		if (!s.skyCustomOpen)
			for (int j = 0; j < 3; ++j) s.skyTintCustom[j] = m.skyColor[j];
	}
	return s.skyTintActive;
}

int CloudTintIndex(const M& m) {
	Session& s = Local();
	if (!m.hasWorld) return 0;
	if (!s.cloudCustomOpen)
		for (int j = 0; j < 3; ++j) s.cloudCustom[j] = m.cloudColor[j];
	if (!m.cloudTinted) return 0;
	for (int j = 1; j < 9; ++j)
		if (Same(kCloudTints[j].rgb, m.cloudColor)) return j;
	return 9;
}

void SkySendTint(PanelCtx& c, int index) {
	if (index <= 0 || index >= 9) { c.act.Run("mirv_sky color default"); return; }
	const uint32_t rgb = kSkyTints[index].rgb;
	c.act.Run("mirv_sky color %d %d %d %d", R(rgb), G(rgb), B(rgb), (int)std::lround(Local().skyTintBrightness));
}

const char* ActiveSkyLabel(const M& m) {
	if (m.skyCurrent.empty()) return T("Map default");
	for (const auto& e : m.skies)
		if (e.name == m.skyCurrent) return e.label.empty() ? e.name.c_str() : e.label.c_str();
	return m.skyCurrent.c_str();
}

bool OrientBroken(const M& m) { return !m.skyOrientOk || m.skyEnts <= 0; }

std::string OrientSummary(const M& m) {
	if (OrientBroken(m)) return T("Unavailable");
	if (m.skyYaw == 0.0f && m.skyPitch == 0.0f && !m.skyMirror) return T("Map aligned");
	std::string s = Fmt("%d\xC2\xB0 \xC2\xB7 %d\xC2\xB0", (int)std::lround(m.skyYaw), (int)std::lround(m.skyPitch));
	if (m.skyMirror) s += kDot + std::string(T("flipped"));
	return s;
}

std::string CloudSummary(const M& m) {
	if (m.cloudMats <= 0) return T("No clouds here");
	if (Local().cloudsHidden || m.cloudDensity <= 0.0f) return T("Hidden");
	return std::string(Fmt("%.2fx", (double)m.cloudDensity)) + kDot + TN(m.cloudMats, "{0} mat", "{0} mats");
}

// A slider whose command is "<prefix> <value> quiet", as the Panorama sliderRow with `cmd` sent it.
void CmdRow(PanelCtx& c, Column& col, const char* id, const Def& d, float cur, const char* prefix, bool enabled = true) {
	float v = 0.0f;
	if (ValueRow(col, id, d, cur, v, enabled)) c.act.Run("%s %.*f quiet", prefix, d.decimals, (double)v);
}

// The skybox grid: three tiles to a row, the current one lit. Right-clicking one of your own arms it
// for deletion; the armed tile shows a cross and the next click on it deletes it.
void SkyGrid(PanelCtx& c, Column& col, bool builtin) {
	const M& m = c.m.look;
	Session& s = Local();
	std::vector<const M::Skybox*> list;
	for (const auto& e : m.skies)
		if (e.builtin == builtin) list.push_back(&e);
	if (list.empty()) {
		if (!builtin) NoteRow(col, T("Pick any image or HDRI and it becomes a skybox. A 2:1 equirectangular panorama works best."), Ink::Soft);
		return;
	}
	// Three tiles a row, each the sky's own panorama (the horizon band, read from the sky's texture by
	// the host; a plain panel until it arrives) with the name under it. Names wrap, never cut: a grid
	// row is as tall as its tallest name.
	const int perRow = 3;
	const float gap = S(6.0f);
	const float w = std::floor((col.Right() - col.Left() - gap * (float)(perRow - 1)) / (float)perRow);
	const float picH = std::floor(w * 0.5f);
	const float lineH = TextSize(FontRole::SmallStrong, "Ag").y;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float clipMinY = dl->GetClipRectMin().y;
	const float clipMaxY = dl->GetClipRectMax().y;
	const float rad = S(Surf().controlRadius);
	ImGui::PushID(builtin ? "stock" : "custom");
	for (size_t i = 0; i < list.size(); i += perRow) {
		const char* starts[perRow][4];
		const char* ends[perRow][4];
		int lines[perRow] = {};
		int tallest = 1;
		for (int k = 0; k < perRow && i + k < list.size(); ++k) {
			const M::Skybox& e = *list[i + k];
			const char* label = e.label.empty() ? e.name.c_str() : e.label.c_str();
			lines[k] = std::max(1, WrapLines(FontRole::SmallStrong, label, w - S(12.0f), starts[k], ends[k], 4));
			tallest = std::max(tallest, lines[k]);
		}
		const Rect row = col.Row((picH + S(6.0f) + lineH * (float)tallest + S(6.0f)) / Scale());
		// Skip off-screen rows BEFORE calling RequestImage("sky:...") or submitting draw commands.
		if (row.max.y < clipMinY || row.min.y > clipMaxY) continue;
		for (int k = 0; k < perRow && i + k < list.size(); ++k) {
			const M::Skybox& e = *list[i + k];
			const float x = row.min.x + (w + gap) * (float)k;
			const Rect tile(x, row.min.y, x + w, row.max.y);
			const bool current = e.name == m.skyCurrent;
			const bool armed = !builtin && s.skyPendingDelete == e.name;
			ImGui::PushID((int)(i + k));
			const ImGuiID id = ImGui::GetID("t");
			ImGui::ItemAdd(ImRect(tile.min, tile.max), id);
			bool hovered = false, held = false;
			if (ImGui::ButtonBehavior(ImRect(tile.min, tile.max), id, &hovered, &held)) {
				if (armed) {
					c.act.Run("mirv_filmmaker world sky delete \"%s\"", e.name.c_str());
					s.skyPendingDelete.clear();
				} else c.act.Run("mirv_filmmaker world sky apply \"%s\"", e.name.c_str());
			}
			if (!builtin && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
				s.skyPendingDelete = armed ? std::string() : e.name;
			dl->AddRectFilled(tile.min, tile.max, current ? Acc().tint : Surf().field, rad);
			if (hovered && !current) dl->AddRectFilled(tile.min, tile.max, Rgb(0xffffff, 0x0c), rad);
			const Rect pic(tile.min.x + S(3.0f), tile.min.y + S(3.0f), tile.max.x - S(3.0f), tile.min.y + S(3.0f) + picH - S(3.0f));
			const ImageInfo img = e.material.empty() ? ImageInfo{} : RequestImage(Fmt("sky:%s", e.material.c_str()));
			if (img.texture) dl->AddImageRounded((ImTextureID)(uintptr_t)img.texture, pic.min, pic.max, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rad * 0.7f);
			else dl->AddRectFilledMultiColor(pic.min, pic.max, Rgb(0x3a4a66), Rgb(0x3a4a66), Rgb(0x8d8170), Rgb(0x8d8170));
			float ty = pic.max.y + S(5.0f);
			for (int l = 0; l < lines[k]; ++l, ty += lineH)
				Text(dl, FontRole::SmallStrong, ImVec2(tile.min.x + S(6.0f), ty), current ? Acc().base : Ink::Body, starts[k][l], ends[k][l]);
			const ImU32 edge = armed ? Ink::Danger : (current ? Acc().base : Surf().fieldLine);
			dl->AddRect(tile.min, tile.max, edge, rad, 0, armed || current ? S(1.5f) : 1.0f);
			if (armed) DrawIcon(dl, Icon::Close, ImVec2(pic.max.x - S(9.0f), pic.min.y + S(9.0f)), S(11.0f), Ink::Danger);
			else if (current) DrawIcon(dl, Icon::Check, ImVec2(pic.max.x - S(9.0f), pic.min.y + S(9.0f)), S(11.0f), Acc().base);
			ImGui::PopID();
		}
	}
	ImGui::PopID();
}

} // namespace

// ---------------------------------------------------------------------------------------------- sun & exposure

void SunExposureCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
	const bool isAuto = !(m.exposurePinned > 0.0f);

	if (Group(c, col, "config.look.sun.tod", T("Time of day"), true)) {
		const char* names[6];
		for (int i = 0; i < 6; ++i) names[i] = T(kTod[i].name);
		const int pick = CfgCam::PickRow(col, "tod", T("Time of day"), names, 6, MatchedTod(m), T(kChoose), true,
			TX("Each sets a fixed exposure: dawn 0.55, day 1.00, golden 0.85, dusk 0.35, night 0.10, moonlit 0.22."));
		if (pick >= 0) c.act.Run("mirv_filmmaker world exposure %.2f quiet", (double)kTod[pick].exposure);
		// The value has no "off" position, so it parks at the neutral 1.0 while auto is active.
		const Def d = { -1, TX("Exposure"), 0.02f, 4.0f, 2, "", false,
			TX("Muzzle flashes still glow and renders keep it. 0.10 night, 0.35 dusk, 1.0 neutral.") };
		CmdRow(c, col, "exposure", d, isAuto ? 1.0f : m.exposurePinned, "mirv_filmmaker world exposure");
		const char* labels[1] = { T("Auto exposure") };
		const bool on[1] = { isAuto && !m.exposureAdapt };
		if (ButtonRow(col, "metering", T("Metering"), labels, 1, on) == 0) {
			c.act.Run("mirv_filmmaker world exposure auto quiet");
			if (m.exposureAdapt) c.act.Run("mirv_filmmaker world exposure adapt off quiet");
		}
		if (SwitchPress(col, "eyeadapt", TX("Eye adaptation"), m.exposureAdapt,
			TX("Measures the live HDR scene luminance and smoothly adapts exposure even when Sky and Lighting are off."))) {
			if (!m.exposureAdapt) c.act.Run("mirv_filmmaker world exposure auto quiet");
			c.act.Run("mirv_filmmaker world exposure adapt %s quiet", m.exposureAdapt ? "off" : "on");
		}
		if (m.exposureAdapt) {
			CmdRow(c, col, "adaptspeed", { -1, TX("Adaptation speed"), 0.1f, 20.0f, 1, " st/s", false,
				TX("How quickly exposure adapts when moving between dark and bright areas.") },
				m.exposureSpeed, "mirv_filmmaker world exposure speed");
			CmdRow(c, col, "adaptcomp", { -1, TX("Exposure bias"), -4.0f, 4.0f, 2, " EV", false,
				TX("Shifts the target brightness up or down in stops while adapting.") },
				m.exposureComp, "mirv_filmmaker world exposure compensation");
			const char* note = !isAuto
				? T("Exposure is pinned above; press Auto exposure to let adaptation run.")
				: TF("Adapting \xC2\xB7 exposure {0}", m.exposureAdapted > 0.0f ? Fmt("%.2f", (double)m.exposureAdapted) : "-");
			Status(col, note);
		}
	}

	if (Group(c, col, "config.look.sun.sun", T("Sun"), true)) {
		const int tint = SunTintIndex(m);
		if (!s.sunCustomOpen && tint == 9)
			for (int j = 0; j < 3; ++j) s.sunCustom[j] = m.lightRgb[j];
		const int hit = TintRow(col, "suntint", T("Sun colour"), kLightTints, 9, tint, s.sunCustom);
		if (hit >= 0 && hit < 9) {
			s.sunCustomOpen = false;
			const uint32_t rgb = kLightTints[hit].rgb;
			c.act.Run("mirv_filmmaker world light tint %d %d %d quiet", R(rgb), G(rgb), B(rgb));
		} else if (hit == 9) s.sunCustomOpen = true;
		if (s.sunCustomOpen) {
			SubHead(col, T("CUSTOM SUN TINT"));
			if (Channels(col, "suncustom", s.sunCustom))
				c.act.Run("mirv_filmmaker world light tint %d %d %d quiet", s.sunCustom[0], s.sunCustom[1], s.sunCustom[2]);
		}
		CmdRow(c, col, "amount", { -1, TX("Sun tint amount"), 0, 1, 2, "", true,
			TX("0.00 keeps the map\xE2\x80\x99s own light, 1.00 is the full tint. The tint never makes the sun brighter.") },
			m.lightAmount, "mirv_filmmaker world light amount");
		CmdRow(c, col, "yaw", { -1, TX("Rotate"), 0, 360, 1, "\xC2\xB0", false,
			TX("Turns the sun\xE2\x80\x99s compass direction at the same height. Some maps keep their own shadow direction; Environment lighting moves shadows too.") },
			m.sunYaw, "mirv_filmmaker world light yaw");
		CmdRow(c, col, "pitch", { -1, TX("Tilt"), -90, 90, 1, "\xC2\xB0", false,
			TX("Raises (+) or lowers (-) the sun. Whether shadows follow depends on the map.") },
			m.sunPitch, "mirv_filmmaker world light pitch");
		CmdRow(c, col, "glow", { -1, TX("Bloom size"), 0.25f, 2.0f, 2, "x", false,
			TX("Size of the glow around the sun. Separate from its brightness.") },
			m.sunGlowSize, "mirv_filmmaker world sun glow_size");

		SubHead(col, T("Light sources & shadows"));
		// The Environment lighting owns them while its scene is on: shown, not changeable.
		const bool owned = m.sceneOn;
		if (SwitchPress(col, "engine", TX("CS2 lights"), m.engineLights,
			TX("CS2\xE2\x80\x99s own sun and lamps. Shadows only show while these are on. Baked lighting stays either way."), !owned))
			c.act.Run("mirv_filmmaker world light enabled toggle");
		const bool anyShadow = m.bakedShadows || m.dynamicShadows;
		if (SwitchPress(col, "shadows", TX("CS2 shadows"), anyShadow,
			TX("Turns both shadow switches below on or off at once."), !owned))
			c.act.Run("mirv_filmmaker world shadows %s", anyShadow ? "off" : "on");
		if (SwitchPress(col, "baked", TX("Baked shadows"), m.bakedShadows,
			TX("Shadows built into the map. Turning them off also removes some plant shadows."), !owned))
			c.act.Run("mirv_filmmaker world bakedshadows toggle");
		if (SwitchPress(col, "live", TX("Live shadows"), m.dynamicShadows,
			TX("Shadows CS2 draws live, such as from players."), !owned))
			c.act.Run("mirv_filmmaker world dynamicshadows toggle");
		Status(col, owned ? T("Lit by the Environment lighting") : "");
		Status(col, m.shadowsOk ? "" : T("Shadow control is unavailable on this CS2 build."), Ink::Danger);

		const char* disc[2] = { m.lightUniform ? T("Color only") : T("Filter / dim"), m.sunVisible ? T("Hide sun") : T("Show sun") };
		const bool lit[2] = { !m.lightUniform, !m.sunVisible };
		const int press = ButtonRow(col, "disc", T("Sun disc"), disc, 2, lit);
		if (press == 0) c.act.Run("mirv_filmmaker world light mode %s", m.lightUniform ? "filtered" : "uniform");
		else if (press == 1) c.act.Run("mirv_filmmaker world sun visible %s", m.sunVisible ? "0" : "1");
		Status(col, m.lightOk ? "" : T("Sun controls are unavailable on this CS2 build."), Ink::Danger);
		Status(col, m.lightRotationOk ? "" : T("Sun direction is unavailable on this CS2 build."), Ink::Danger);
	}
}

// ---------------------------------------------------------------------------------------------- skybox & clouds

void SkyboxCloudsCard(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();

	if (Group(c, col, "config.look.skybox.skybox", T("Skybox"), true, ActiveSkyLabel(m))) {
		float& lib = c.Value("config.look.skybox.library", 0.0f);
		int library = lib > 0.5f ? 1 : 0;
		const char* libs[2] = { T("Custom"), "CS2" };
		if (SegmentedRow("library", col, T("Library"), libs, 2, library)) { lib = (float)library; c.ui.Touch(); }
		Tooltip(T("Custom shows the skyboxes you built; CS2 shows the game\xE2\x80\x99s own."));
		{
			const Rect row = col.Row(Surf().controlH);
			const float dw = ButtonWidth(T("Map default"));
			const float gap = S(6.0f);
			if (Button("create", Rect(row.min.x, row.min.y, row.max.x - dw - gap, row.max.y), T("+  Create custom skybox"), ButtonKind::Primary,
				!m.skyBuildBusy && m.skyBuildCan))
				c.act.Run("mirv_filmmaker world skybuild pick");
			if (Button("mapdefault", Rect(row.max.x - dw, row.min.y, row.max.x, row.max.y), T("Map default"),
				m.skyCurrent.empty() ? ButtonKind::Primary : ButtonKind::Plain))
				c.act.Run("mirv_filmmaker world sky default");
		}
		col.Gap(4.0f);
		SkyGrid(c, col, library == 1);
		bool hasCustom = false;
		for (const auto& e : m.skies) hasCustom = hasCustom || !e.builtin;
		if (!s.skyPendingDelete.empty())
			Status(col, TF("Click the \xE2\x9C\x95 to delete \xE2\x80\x9C{0}\xE2\x80\x9D, or right-click again to cancel.", s.skyPendingDelete.c_str()), Ink::Danger);
		else Status(col, (library == 0 && hasCustom) ? T("Right-click a skybox to delete it.") : "");
		Status(col, m.skyBuildMsg.c_str(), m.skyBuildFailed ? Ink::Danger : Acc().base);
	}

	if (Group(c, col, "config.look.skybox.orient", T("Orientation"), false, OrientSummary(m).c_str())) {
		NoteRow(col, T("Place the camera where you want it, then drag. This never moves the camera."), Ink::Faint);
		CmdRow(c, col, "skyyaw", { -1, TX("Rotate"), 0, 360, 0, "\xC2\xB0", false,
			TX("Spins the skybox; the horizon stays level.") },
			m.skyYaw, "mirv_filmmaker world skyorient yaw");
		CmdRow(c, col, "skypitch", { -1, TX("Tilt"), -180, 180, 0, "\xC2\xB0", false, nullptr }, m.skyPitch, "mirv_filmmaker world skyorient pitch");
		if (SwitchPress(col, "mirror", TX("Flip left / right"), m.skyMirror, nullptr))
			c.act.Run("mirv_filmmaker world skyorient mirror %s quiet", m.skyMirror ? "0" : "1");
		SubHead(col, T("APPLIES TO"));
		{
			// "Neither" is reachable from the console; no cell is lit for it.
			int target = (m.skyMoveSky && m.skyMoveFog) ? 2 : (m.skyMoveSky ? 0 : (m.skyMoveFog ? 1 : -1));
			const char* labels[3] = { T("Skybox"), T("Fog / smoke"), T("Both") };
			const Rect row = col.Row();
			if (Segmented("target", row, labels, 3, target)) {
				c.act.Run("mirv_filmmaker world skyorient target sky %s quiet", target == 1 ? "0" : "1");
				c.act.Run("mirv_filmmaker world skyorient target fog %s quiet", target == 0 ? "0" : "1");
			}
		}
		{
			const Rect row = col.Row(Surf().controlH);
			const float bw = ButtonWidth(T("Reset"));
			if (Button("orientreset", Rect(row.max.x - bw, row.min.y, row.max.x, row.max.y), T("Reset"), ButtonKind::Quiet))
				c.act.Run("mirv_filmmaker world skyorient reset");
		}
		Status(col, !m.skyOrientOk ? T("Live orientation is unavailable on this CS2 build.")
			: (m.skyEnts <= 0 ? T("No sky yet; load a map, then try again.") : ""), Ink::Danger);

		// The sky tint: `mirv_sky color`, the sky dome itself.
		SubHead(col, T("Sky tint"));
		const int sel = SkyTintIndex(m);
		const int hit = TintRow(col, "skytint", nullptr, kSkyTints, 9, sel == kSkyTintCustom ? 9 : sel, s.skyTintCustom);
		if (hit >= 0 && hit < 9) {
			s.skyTintActive = hit;
			s.skyCustomOpen = false;
			SkySendTint(c, hit);
		} else if (hit == 9) {
			s.skyTintActive = kSkyTintCustom;
			s.skyCustomOpen = true;
		}
		if (s.skyCustomOpen) {
			SubHead(col, T("CUSTOM SKY TINT"));
			if (Channels(col, "skycustom", s.skyTintCustom))
				c.act.Run("mirv_sky color %d %d %d %d", s.skyTintCustom[0], s.skyTintCustom[1], s.skyTintCustom[2], (int)std::lround(s.skyTintBrightness));
		}
		const Def d = { -1, TX("Sky brightness"), 0, 255, 0, "", false,
			TX("Dims or lifts the whole sky. Only works while a tint other than Default is chosen.") };
		float v = 0.0f;
		if (ValueRow(col, "skybright", d, s.skyTintBrightness, v)) {
			s.skyTintBrightness = v;
			if (s.skyTintActive == kSkyTintCustom)
				c.act.Run("mirv_sky color %d %d %d %d", s.skyTintCustom[0], s.skyTintCustom[1], s.skyTintCustom[2], (int)std::lround(v));
			else SkySendTint(c, s.skyTintActive);
		}
	}

	if (m.cloudDensity > 0.0f) s.cloudDensityBeforeHide = m.cloudDensity;
	if (Group(c, col, "config.look.skybox.clouds", T("Clouds"), false, CloudSummary(m).c_str())) {
		SubHead(col, T("COLOUR"));
		const int sel = CloudTintIndex(m);
		const int hit = TintRow(col, "cloudtint", nullptr, kCloudTints, 9, sel, s.cloudCustom);
		if (hit == 0) {
			s.cloudCustomOpen = false;
			c.act.Run("mirv_sky clouds color default");
		} else if (hit > 0 && hit < 9) {
			s.cloudCustomOpen = false;
			const uint32_t rgb = kCloudTints[hit].rgb;
			c.act.Run("mirv_sky clouds color %d %d %d", R(rgb), G(rgb), B(rgb));
		} else if (hit == 9) s.cloudCustomOpen = true;
		if (s.cloudCustomOpen) {
			SubHead(col, T("CUSTOM CLOUD COLOUR"));
			if (Channels(col, "cloudcustom", s.cloudCustom))
				c.act.Run("mirv_sky clouds color %d %d %d", s.cloudCustom[0], s.cloudCustom[1], s.cloudCustom[2]);
		}
		SubHead(col, T("SHAPE"));
		CmdRow(c, col, "density", { -1, TX("Density"), 0, 2, 2, "x", true,
			TX("0 clears the sky, 1.00 is the map\xE2\x80\x99s own clouds. Above about 1.5 the cover is solid.") },
			m.cloudDensity, "mirv_filmmaker world clouds density");
		CmdRow(c, col, "size", { -1, TX("Cloud size"), 0.1f, 4, 2, "x", false,
			TX("Below 1 gives fewer, bigger clouds; above 1 gives smaller, busier ones.") },
			m.cloudSize, "mirv_filmmaker world clouds size");
		CmdRow(c, col, "drift", { -1, TX("Drift speed"), 0, 8, 2, "x", true,
			TX("How fast the clouds move. 0 holds them still for a locked-off shot.") },
			m.cloudDrift, "mirv_filmmaker world clouds drift");
		CmdRow(c, col, "bright", { -1, TX("Cloud brightness"), 0, 3, 2, "x", false, nullptr }, m.cloudBright, "mirv_filmmaker world clouds brightness");
		const char* labels[2] = { T("Hide clouds"), T("Reset") };
		const bool lit[2] = { s.cloudsHidden, false };
		const int press = ButtonRow(col, "cloudactions", nullptr, labels, 2, lit);
		if (press == 0) {
			s.cloudsHidden = !s.cloudsHidden;
			// Drives the cloud opacity: some maps pack their visible sun into the cloud material.
			c.act.Run("mirv_filmmaker world clouds density %s quiet", s.cloudsHidden ? "0" : NumG(s.cloudDensityBeforeHide));
		} else if (press == 1) {
			c.act.Run("mirv_filmmaker world clouds reset");
			c.act.Run("mirv_sky clouds color default");
		}
		Status(col, m.cloudMats <= 0 ? T("No clouds found yet on this map. Move a slider to look again.") : "", Ink::Faint);
	}
}

// ---------------------------------------------------------------------------------------------- summaries

std::string SunSummary(const M& m) {
	const bool isAuto = !(m.exposurePinned > 0.0f);
	const int tod = MatchedTod(m);
	std::string s = isAuto ? (m.exposureAdapt ? T("Eye adaptation") : T("Auto exposure"))
		: (tod >= 0 ? T(kTod[tod].name) : TF("Exposure {0}", Fmt("%.2f", (double)m.exposurePinned)));
	s += kDot;
	s += TF("sun {0}\xC2\xB0", (int)std::lround(m.sunYaw));
	const int tint = SunTintIndex(m);
	if (tint != 0 && m.lightAmount > 0.001f) {
		s += kDot;
		s += tint == 9 ? T("custom") : T(kLightTints[tint].name);
		s += Fmt(" %d%%", (int)std::lround(m.lightAmount * 100.0f));
	}
	return s;
}

std::string SkyboxSummary(const M& m) {
	std::string s = ActiveSkyLabel(m);
	s += kDot;
	s += Fmt("%d\xC2\xB0", (int)std::lround(m.skyYaw));
	if (m.skyMirror) s += std::string(" ") + T("flipped");
	s += kDot;
	s += m.cloudMats <= 0 ? T("clouds none") : TF("clouds {0}x", Fmt("%.2f", (double)m.cloudDensity));
	return s;
}

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
