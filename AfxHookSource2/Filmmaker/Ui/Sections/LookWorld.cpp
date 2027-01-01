// Config › Look: CS2's own sun, exposure, skybox, orientation and clouds — consolidated as helper
// blocks rendered inside the unified Ray Tracing card (Sky & HDRI, Sun & Light, Exposure & Tone) so
// zero legacy cards duplicate lighting or sky controls while preserving every native CS2 control
// when Ray Tracing or RT Filmic Post is Off.
// The skybox tiles show the sky's own panorama: the host reads it from the sky's material and texture
// (UiDraw.h RequestImage, "sky:<material>").

#include "LookScene.h"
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

// A slider whose command is "<prefix> <value> quiet", as the Panorama sliderRow with `cmd` sent it.
void CmdRow(PanelCtx& c, Column& col, const char* id, const Def& d, float cur, const char* prefix, bool enabled = true,
	bool hasDefault = false, float defaultValue = 0.0f) {
	float v = 0.0f;
	if (ValueRow(col, id, d, cur, v, enabled, hasDefault, defaultValue)) c.act.Run("%s %.*f quiet", prefix, d.decimals, (double)v);
}

// The skybox grid: adaptive 2 or 3 tiles to a row, the current one lit. Right-clicking one of your own
// (or clicking its hover close icon) arms it for deletion; the next click on it deletes it.
void SkyGrid(PanelCtx& c, Column& col, bool builtin) {
	const M& m = c.m.look;
	Session& s = Local();
	std::vector<const M::Skybox*> list;
	for (const auto& e : m.skies)
		if (e.builtin == builtin) list.push_back(&e);
	if (list.empty()) {
		if (!builtin) NoteRow(col, T("Pick any image or HDRI and it becomes a skybox. A 2:1 equirectangular panorama works best."), Ink::Soft);
		else NoteRow(col, T("No sky yet; load a map, then try again."), Ink::Faint);
		return;
	}
	const float avail = col.Right() - col.Left();
	const int perRow = avail < S(290.0f) ? 2 : 3;
	const float gap = S(6.0f);
	const float w = std::floor((avail - gap * (float)(perRow - 1)) / (float)perRow);
	const float picH = std::floor(w * 0.5f);
	const float lineH = TextSize(FontRole::SmallStrong, "Ag").y;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float clipMinY = dl->GetClipRectMin().y;
	const float clipMaxY = dl->GetClipRectMax().y;
	const float rad = S(Surf().controlRadius);
	const ImU32 skyTop = Mix(Surf().field, Edge::View, 0.24f);
	const ImU32 skyBot = Mix(Surf().field, Tone::TeamT, 0.20f);
	ImGui::PushID(builtin ? "stock" : "custom");
	for (size_t i = 0; i < list.size(); i += (size_t)perRow) {
		const char* starts[3][4];
		const char* ends[3][4];
		int lines[3] = {};
		int tallest = 1;
		for (int k = 0; k < perRow && i + (size_t)k < list.size(); ++k) {
			const M::Skybox& e = *list[i + (size_t)k];
			const char* label = e.label.empty() ? e.name.c_str() : e.label.c_str();
			lines[k] = std::max(1, WrapLines(FontRole::SmallStrong, label, w - S(12.0f), starts[k], ends[k], 4));
			tallest = std::max(tallest, lines[k]);
		}
		const Rect row = col.Row((picH + S(6.0f) + lineH * (float)tallest + S(6.0f)) / Scale());
		// Skip off-screen rows BEFORE calling RequestImage("sky:...") or submitting draw commands.
		if (row.max.y < clipMinY || row.min.y > clipMaxY) continue;
		for (int k = 0; k < perRow && i + (size_t)k < list.size(); ++k) {
			const M::Skybox& e = *list[i + (size_t)k];
			const float x = row.min.x + (w + gap) * (float)k;
			const Rect tile(x, row.min.y, x + w, row.max.y);
			const bool current = e.name == m.skyCurrent;
			const bool armed = !builtin && s.skyPendingDelete == e.name;
			const Rect pic(tile.min.x + S(3.0f), tile.min.y + S(3.0f), tile.max.x - S(3.0f), tile.min.y + picH);
			const Rect delBtn(pic.max.x - S(20.0f), pic.min.y + S(2.0f), pic.max.x - S(2.0f), pic.min.y + S(20.0f));
			ImGui::PushID((int)(i + (size_t)k));
			const ImGuiID id = ImGui::GetID("t");
			ImGui::ItemAdd(ImRect(tile.min, tile.max), id);
			bool hovered = false, held = false;
			const bool clicked = ImGui::ButtonBehavior(ImRect(tile.min, tile.max), id, &hovered, &held);
			if (clicked) {
				const bool overDel = !builtin && delBtn.Contains(ImGui::GetIO().MousePos);
				if (armed) {
					c.act.Run("mirv_filmmaker world sky delete \"%s\"", e.name.c_str());
					s.skyPendingDelete.clear();
				} else if (overDel) {
					s.skyPendingDelete = e.name;
				} else {
					c.act.Run("mirv_filmmaker world sky apply \"%s\"", e.name.c_str());
				}
			}
			if (!builtin && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
				s.skyPendingDelete = armed ? std::string() : e.name;
			dl->AddRectFilled(tile.min, tile.max, current ? Acc().tint : Surf().field, rad);
			if (hovered && !current) dl->AddRectFilled(tile.min, tile.max, Wash(0x0c), rad);
			const ImageInfo img = e.material.empty() ? ImageInfo{} : RequestImage(Fmt("sky:%s", e.material.c_str()));
			if (img.texture) dl->AddImageRounded((ImTextureID)(uintptr_t)img.texture, pic.min, pic.max, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rad * 0.7f);
			else dl->AddRectFilledMultiColor(pic.min, pic.max, skyTop, skyTop, skyBot, skyBot);
			float ty = pic.max.y + S(5.0f);
			for (int l = 0; l < lines[k]; ++l, ty += lineH)
				Text(dl, FontRole::SmallStrong, ImVec2(tile.min.x + S(6.0f), ty), current ? Acc().base : Ink::Body, starts[k][l], ends[k][l]);
			const ImU32 edge = armed ? Ink::Danger : (current ? Acc().base : Surf().fieldLine);
			dl->AddRect(tile.min, tile.max, edge, rad, 0, armed || current ? S(1.5f) : 1.0f);
			if (armed) {
				dl->AddRectFilled(delBtn.min, delBtn.max, Tone::HudScrim, S(3.0f));
				DrawIcon(dl, Icon::Close, delBtn.Center(), S(10.0f), Ink::Danger);
			} else if (!builtin && hovered) {
				dl->AddRectFilled(delBtn.min, delBtn.max, Tone::HudScrim, S(3.0f));
				DrawIcon(dl, Icon::Close, delBtn.Center(), S(10.0f), Ink::Muted);
			} else if (current) {
				DrawIcon(dl, Icon::Check, ImVec2(pic.max.x - S(9.0f), pic.min.y + S(9.0f)), S(11.0f), Acc().base);
			}
			ImGui::PopID();
		}
	}
	ImGui::PopID();
}

} // namespace

// ---------------------------------------------------------------------------------------------- consolidated Ray Tracing helpers

const char* ActiveSkyLabel(const M& m) {
	if (m.skyCurrent.empty()) return T("Map default");
	for (const auto& e : m.skies)
		if (e.name == m.skyCurrent) return e.label.empty() ? e.name.c_str() : e.label.c_str();
	return m.skyCurrent.c_str();
}

void RtWorldNativeExposureRows(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	const bool isAuto = !(m.exposurePinned > 0.0f);
	const char* names[6];
	for (int i = 0; i < 6; ++i) names[i] = T(kTod[i].name);
	const char* tip = T("Each sets a fixed exposure: dawn 0.55, day 1.00, golden 0.85, dusk 0.35, night 0.10, moonlit 0.22.");
	const char* tips[6] = { tip, tip, tip, tip, tip, tip };
	const int pick = OptionChips("tod", col, T("Time of day"), names, 6, MatchedTod(m), true, nullptr, tips);
	if (pick >= 0) c.act.Run("mirv_filmmaker world exposure %.2f quiet", (double)kTod[pick].exposure);
	// The value has no "off" position, so it parks at the neutral 1.0 while auto is active.
	const Def d = { -1, TX("Exposure"), 0.02f, 4.0f, 2, "", false,
		TX("Muzzle flashes still glow and renders keep it. 0.10 night, 0.35 dusk, 1.0 neutral.") };
	CmdRow(c, col, "exposure", d, isAuto ? 1.0f : m.exposurePinned, "mirv_filmmaker world exposure", true, true, 1.0f);
	const char* labels[1] = { T("Auto exposure") };
	const bool on[1] = { isAuto && !m.exposureAdapt };
	if (ButtonRow(col, "metering", T("Metering"), labels, 1, on) == 0) {
		c.act.Run("mirv_filmmaker world exposure auto quiet");
		if (m.exposureAdapt) c.act.Run("mirv_filmmaker world exposure adapt off quiet");
	}
	if (SwitchPress(col, "eyeadapt", TX("Eye adaptation"), m.exposureAdapt,
		TX("Measures the live HDR scene luminance and smoothly adapts exposure using CS2\xE2\x80\x99s native exposure curve."))) {
		if (!m.exposureAdapt) c.act.Run("mirv_filmmaker world exposure auto quiet");
		c.act.Run("mirv_filmmaker world exposure adapt %s quiet", m.exposureAdapt ? "off" : "on");
	}
	// Always drawn, greyed while the switch is off, so flipping it never moves the rows below.
	CmdRow(c, col, "adaptspeed", { -1, TX("Adaptation speed"), 0.1f, 20.0f, 1, " st/s", false,
		TX("How quickly exposure adapts when moving between dark and bright areas.") },
		m.exposureSpeed, "mirv_filmmaker world exposure speed", m.exposureAdapt, true, 2.0f);
	CmdRow(c, col, "adaptcomp", { -1, TX("Exposure bias"), -4.0f, 4.0f, 2, " EV", false,
		TX("Shifts the target brightness up or down in stops while adapting.") },
		m.exposureComp, "mirv_filmmaker world exposure compensation", m.exposureAdapt, true, 0.0f);
	if (m.exposureAdapt && !isAuto) {
		if (NoticeBanner("todpinned", col, NoticeTone::Warn,
			T("Exposure is pinned above; press Auto exposure to let adaptation run."),
			nullptr, T("Auto exposure"), ButtonKind::Plain))
			c.act.Run("mirv_filmmaker world exposure auto quiet");
	} else {
		NoteRow(col, TF("Adapting \xC2\xB7 exposure {0}", m.exposureAdapt && m.exposureAdapted > 0.0f ? Fmt("%.2f", (double)m.exposureAdapted) : "-"),
			m.exposureAdapt ? Ink::Muted : Ink::Faint);
	}
}

void RtWorldNativeSunRows(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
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
		m.lightAmount, "mirv_filmmaker world light amount", true, true, 1.0f);
	CmdRow(c, col, "yaw", { -1, TX("Rotate"), 0, 360, 1, "\xC2\xB0", false,
		TX("Turns CS2\xE2\x80\x99s sun compass direction. Turn Ray Tracing on for full dynamic shadows in any direction.") },
		m.sunYaw, "mirv_filmmaker world light yaw", true, true, 0.0f);
	CmdRow(c, col, "pitch", { -1, TX("Tilt"), -90, 90, 1, "\xC2\xB0", false,
		TX("Raises (+) or lowers (-) CS2\xE2\x80\x99s sun.") },
		m.sunPitch, "mirv_filmmaker world light pitch", true, true, 0.0f);
	CmdRow(c, col, "glow", { -1, TX("Bloom size"), 0.25f, 2.0f, 2, "x", false,
		TX("Size of the glow around the sun. Separate from its brightness.") },
		m.sunGlowSize, "mirv_filmmaker world sun glow_size", true, true, 1.0f);

	const char* disc[2] = { m.lightUniform ? T("Color only") : T("Filter / dim"), m.sunVisible ? T("Hide sun") : T("Show sun") };
	const bool lit[2] = { !m.lightUniform, !m.sunVisible };
	const int press = ButtonRow(col, "disc", T("Sun disc"), disc, 2, lit);
	if (press == 0) c.act.Run("mirv_filmmaker world light mode %s", m.lightUniform ? "filtered" : "uniform");
	else if (press == 1) c.act.Run("mirv_filmmaker world sun visible %s", m.sunVisible ? "0" : "1");

	bool& srcOpen = c.Flag("config.look.sun.sources", false);
	const bool anyShadow = m.bakedShadows || m.dynamicShadows;
	if (SectionHeader("sunsources", col, T("Light sources & shadows"), srcOpen,
		srcOpen ? nullptr : (m.engineLights && anyShadow ? T("On") : T("Off")))) c.ui.Touch();
	if (srcOpen) {
		if (SwitchPress(col, "engine", TX("CS2 lights"), m.engineLights,
			TX("CS2\xE2\x80\x99s own sun and lamps. Shadows only show while these are on. Baked lighting stays either way.")))
			c.act.Run("mirv_filmmaker world light enabled toggle");
		if (SwitchPress(col, "shadows", TX("CS2 shadows"), anyShadow,
			TX("Turns both shadow switches below on or off at once.")))
			c.act.Run("mirv_filmmaker world shadows %s", anyShadow ? "off" : "on");
		if (SwitchPress(col, "baked", TX("Baked shadows"), m.bakedShadows,
			TX("Shadows built into the map. Turning them off also removes some plant shadows.")))
			c.act.Run("mirv_filmmaker world bakedshadows toggle");
		if (SwitchPress(col, "live", TX("Live shadows"), m.dynamicShadows,
			TX("Shadows CS2 draws live, such as from players.")))
			c.act.Run("mirv_filmmaker world dynamicshadows toggle");
	}
	if (!m.shadowsOk) NoteRow(col, T("Shadow control is unavailable on this CS2 build."), Ink::Danger);
	if (!m.lightOk) NoteRow(col, T("Sun controls are unavailable on this CS2 build."), Ink::Danger);
	if (!m.lightRotationOk) NoteRow(col, T("Sun direction is unavailable on this CS2 build."), Ink::Danger);
}

void RtWorldSkyboxLibraryRows(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
	SubHead(col, T("Skybox library"));
	float& lib = c.Value("config.look.skybox.library", 0.0f);
	int library = lib > 0.5f ? 1 : 0;
	const char* libs[2] = { T("Custom"), "CS2" };
	if (SegmentedRow("library", col, T("Library"), libs, 2, library)) { lib = (float)library; c.ui.Touch(); }
	Tooltip(T("Custom shows imported .hdr, .exr and panorama skyboxes (which automatically light Ray Tracing); CS2 shows the game\xE2\x80\x99s own."));
	{
		const Rect row = col.Row(Surf().controlH);
		const float dw = ButtonWidth(T("Map default"));
		const float gap = S(6.0f);
		if (Button("create", Rect(row.min.x, row.min.y, row.max.x - dw - gap, row.max.y), T("+  Create custom skybox"), ButtonKind::Primary,
			!m.skyBuildBusy && m.skyBuildCan))
			c.act.Run("mirv_filmmaker world skybuild pick");
		if (Button("mapdefault", Rect(row.max.x - dw, row.min.y, row.max.x, row.max.y), T("Map default"),
			m.skyCurrent.empty() ? ButtonKind::Toggled : ButtonKind::Plain))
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

void RtWorldSkyOrientTintRows(PanelCtx& c, Column& col, bool rtActive) {
	const M& m = c.m.look;
	Session& s = Local();
	{
		const Def d = { -1, TX("Rotate"), 0.0f, 360.0f, 0, kDeg, false,
			TX("Spins the HDRI/sky dome and sunlight azimuth live at 0 ms; the horizon stays level.") };
		float v = 0.0f;
		const float curYaw = rtActive ? m.rt.skyYaw : m.skyYaw;
		if (ValueRow(col, "skyyaw", d, curYaw, v)) {
			c.act.Run("mirv_rt sky_rot %s", NumQ(v, 1));
			c.act.Run("mirv_filmmaker world skyorient yaw %.1f quiet", (double)v);
		}
	}
	{
		const Def d = { -1, TX("Tilt"), -89.0f, 89.0f, 0, kDeg, false,
			TX("Tilts the sky dome pitch live at 0 ms without rebuilding sky tables.") };
		float v = 0.0f;
		const float curTilt = rtActive ? m.rt.skyTilt : m.skyPitch;
		if (ValueRow(col, "skypitch", d, curTilt, v)) {
			c.act.Run("mirv_rt sky_tilt %s", NumQ(v, 1));
			c.act.Run("mirv_filmmaker world skyorient pitch %.1f quiet", (double)v);
		}
	}
	{
		const bool curMirror = rtActive ? m.rt.skyMirror : m.skyMirror;
		if (SwitchPress(col, "mirror", TX("Flip left / right"), curMirror,
			TX("Mirrors the sky dome horizontally at 0 ms."))) {
			const int next = curMirror ? 0 : 1;
			c.act.Run("mirv_rt sky_mirror %d", next);
			c.act.Run("mirv_filmmaker world skyorient mirror %d quiet", next);
		}
	}
	if (!rtActive) {
		SubHead(col, T("APPLIES TO"));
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
		if (Button("orientreset", Rect(row.max.x - bw, row.min.y, row.max.x, row.max.y), T("Reset"), ButtonKind::Quiet)) {
			c.act.Run("mirv_rt sky_rot 0");
			c.act.Run("mirv_rt sky_tilt 0");
			c.act.Run("mirv_rt sky_mirror 0");
			c.act.Run("mirv_filmmaker world skyorient reset");
		}
	}
	if (!rtActive) {
		Status(col, !m.skyOrientOk ? T("Live orientation is unavailable on this CS2 build.")
			: (m.skyEnts <= 0 ? T("No sky yet; load a map, then try again.") : ""), Ink::Danger);
	}

	// Sky tint: `mirv_sky color`, also synced at 0 ms into RT via RtGuiSync.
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
	const Def bd = { -1, TX("Sky brightness"), 0, 255, 0, "", false,
		TX("Dims or lifts the whole sky. Works while a tint other than Default is chosen.") };
	float bv = 0.0f;
	// Greyed while the tint is Default, where dragging it would do nothing.
	if (ValueRow(col, "skybright", bd, s.skyTintBrightness, bv, s.skyTintActive != 0, true, 255.0f)) {
		s.skyTintBrightness = bv;
		if (s.skyTintActive == kSkyTintCustom)
			c.act.Run("mirv_sky color %d %d %d %d", s.skyTintCustom[0], s.skyTintCustom[1], s.skyTintCustom[2], (int)std::lround(bv));
		else SkySendTint(c, s.skyTintActive);
	}
}

void RtWorldNativeCloudsRows(PanelCtx& c, Column& col) {
	const M& m = c.m.look;
	Session& s = Local();
	if (m.cloudDensity > 0.0f) s.cloudDensityBeforeHide = m.cloudDensity;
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
		m.cloudDensity, "mirv_filmmaker world clouds density", true, true, 1.0f);
	CmdRow(c, col, "size", { -1, TX("Cloud size"), 0.1f, 4, 2, "x", false,
		TX("Below 1 gives fewer, bigger clouds; above 1 gives smaller, busier ones.") },
		m.cloudSize, "mirv_filmmaker world clouds size", true, true, 1.0f);
	CmdRow(c, col, "drift", { -1, TX("Drift speed"), 0, 8, 2, "x", true,
		TX("How fast the clouds move. 0 holds them still for a locked-off shot.") },
		m.cloudDrift, "mirv_filmmaker world clouds drift", true, true, 1.0f);
	CmdRow(c, col, "bright", { -1, TX("Cloud brightness"), 0, 3, 2, "x", false, nullptr },
		m.cloudBright, "mirv_filmmaker world clouds brightness", true, true, 1.0f);
	const char* labels[2] = { T("Hide clouds"), T("Reset") };
	const bool lit[2] = { s.cloudsHidden, false };
	const int press = ButtonRow(col, "cloudactions", nullptr, labels, 2, lit);
	if (press == 0) {
		s.cloudsHidden = !s.cloudsHidden;
		c.act.Run("mirv_filmmaker world clouds density %s quiet", s.cloudsHidden ? "0" : NumG(s.cloudDensityBeforeHide));
	} else if (press == 1) {
		c.act.Run("mirv_filmmaker world clouds reset");
		c.act.Run("mirv_sky clouds color default");
	}
	Status(col, m.cloudMats <= 0 ? T("No clouds found yet on this map. Move a slider to look again.") : "", Ink::Faint);
}

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
