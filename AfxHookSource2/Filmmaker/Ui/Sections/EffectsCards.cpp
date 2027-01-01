// Config › Effects: the card bodies for Particle packs, Atmosphere and World effects. Ported from
// Panorama/ConfigHudEffectsTabJs.h, ConfigHudAtmosphereTabJs.h and ConfigHudWorldWarpJs.h: the same rows
// in the same order, the same ranges, and the same console line behind each. The Panorama cards' pages
// (Smoke / Look / World tint) are groups here. World effects showed only the chosen effect's settings;
// here every effect's group stays in its place and the ones that do not apply are disabled.

#include "EffectsUi.h"

#include <cstdlib>

namespace Filmmaker {
namespace Ui {
namespace Fx {

using M = EffectsModel;

Session& Local() {
	static Session s;
	return s;
}

void CloseAllPickers() {
	Session& s = Local();
	s.smokeOpen[0] = s.smokeOpen[1] = false;
	s.tintOpen = false;
}

namespace {

constexpr const char* kDeg = "\xC2\xB0";

// ---------------------------------------------------------------------------------------------- particle packs

// The three modes a row can offer, in the order the Panorama segments listed them.
enum Seg : int { SegOn = 0, SegModern, SegOff };

struct FxRowDef {
	const char* id;
	const char* label;
	int cat;               // EffectsModel::FxCategory
	bool modern;           // offers Modern (ParticleFx ModeSupported)
	const char* tip;
};

const FxRowDef kGunfire[] = {
	{ "impacts", TX("Bullet impacts"), M::Impacts, false,
		TX("Sparks and debris from the Povarhok and Insurgency packs. Off keeps the CS2 default.") },
	{ "tracers", TX("Bullet tracers"), M::Tracers, true,
		TX("The light streaks bullets draw in flight. Modern is the MW-style pack; Off keeps the CS2 default.") },
	{ "weaponfx", TX("Muzzle & shells"), M::WeaponFx, true,
		TX("Muzzle flash, smoke and ejected shells. Modern is the MW-style pack; Off keeps the CS2 default.") },
};

// A segmented mode row: On / (Modern) / Off. Returns the picked mode word, nullptr when nothing changed.
const char* ModeRow(Column& col, const char* id, const char* label, bool modern, int mode, const char* tip) {
	const char* labels[3];
	int n = 0;
	labels[n++] = T("On");
	if (modern) labels[n++] = T("Modern");
	labels[n++] = T("Off");
	// Segment index from the engine mode.
	int value = mode == M::FxOff ? n - 1 : (mode == M::FxModern && modern ? 1 : 0);
	const bool changed = SegmentedRow(id, col, label, labels, n, value);
	if (tip && *tip) Tooltip(T(tip));
	if (!changed) return nullptr;
	if (value == n - 1) return "off";
	if (modern && value == 1) return "modern";
	return "on";
}

void FxCategoryRow(PanelCtx& c, Column& col, const FxRowDef& d) {
	const char* word = ModeRow(col, d.id, T(d.label), d.modern, c.m.effects.fxMode[d.cat], d.tip);
	if (word) c.act.Run("mirv_filmmaker fx set %s %s quiet", M::FxWord(d.cat), word);
}

// An on/off row with its own verb (Money on headshot, Flash blindness).
void OnOffRow(PanelCtx& c, Column& col, const char* id, const char* label, bool on, const char* verb, const char* tip) {
	const char* word = ModeRow(col, id, T(label), false, on ? M::FxOn : M::FxOff, tip);
	if (word) c.act.Run("mirv_filmmaker fx %s %s", verb, word);
}

// ---------------------------------------------------------------------------------------------- atmosphere

const Look::Tint kSmokeColours[] = {
	{ "default", 0x000000, TX("default") }, { "white", 0xffffff, TX("white") }, { "red", 0xe0302c, TX("red") },
	{ "green", 0x3fbf4a, TX("green") }, { "blue", 0x3f7fe0, TX("blue") }, { "yellow", 0xe8c93a, TX("yellow") },
	{ "magenta", 0xd84fc4, TX("magenta") }, { "cyan", 0x3fd0d8, TX("cyan") }, { "black", 0x1a1a1a, TX("black") },
};
constexpr int kSmokeCount = (int)(sizeof(kSmokeColours) / sizeof(kSmokeColours[0]));

// The world tint chips: the colour each one sends is the colour it shows.
const Look::Tint kWorldTints[] = {
	{ "off", 0xffffff, TX("Off") }, { TX("magenta"), 0xff3ce0, TX("magenta") }, { TX("crimson"), 0xff5a5a, TX("crimson") },
	{ TX("amber"), 0xffb45a, TX("amber") }, { TX("lime"), 0x9ae86b, TX("lime") }, { TX("cyan"), 0x5ad6ff, TX("cyan") },
	{ TX("azure"), 0x6b9dff, TX("azure") }, { TX("violet"), 0xb06bff, TX("violet") }, { TX("mono"), 0xb4bcc4, TX("mono") },
};
constexpr int kTintCount = (int)(sizeof(kWorldTints) / sizeof(kWorldTints[0]));

int R(uint32_t rgb) { return (int)((rgb >> 16) & 0xFF); }
int G(uint32_t rgb) { return (int)((rgb >> 8) & 0xFF); }
int B(uint32_t rgb) { return (int)(rgb & 0xFF); }

// "255 128 0" -> true with the channels clamped; anything else -> false.
bool ParseTriple(const std::string& s, int out[3]) {
	const char* p = s.c_str();
	for (int i = 0; i < 3; ++i) {
		char* end = nullptr;
		const long v = std::strtol(p, &end, 10);
		if (end == p) return false;
		out[i] = (int)std::clamp(v, 0L, 255L);
		p = end;
	}
	while (*p == ' ') ++p;
	return *p == 0;
}

// The chip a smoke colour name selects: a named swatch, or Custom (kSmokeCount) for anything else.
int SmokeIndex(const std::string& name) {
	for (int i = 0; i < kSmokeCount; ++i)
		if (name == kSmokeColours[i].key) return i;
	return kSmokeCount;
}

// The tint chip the world colour selects: Off when the tint is off, a named chip when the colour is
// one, Custom (kTintCount) otherwise.
int TintIndex(const M& m) {
	if (!m.tintOn) return 0;
	for (int i = 1; i < kTintCount; ++i) {
		const uint32_t rgb = kWorldTints[i].rgb;
		if (m.tintRgb[0] == R(rgb) && m.tintRgb[1] == G(rgb) && m.tintRgb[2] == B(rgb)) return i;
	}
	return kTintCount;
}

// The Panorama applyWorldTint: white puts the map back; any other colour grades the whole scene.
void ApplyWorldTint(PanelCtx& c, int r, int g, int b) {
	if (r == 255 && g == 255 && b == 255) {
		c.act.Run("mirv_filmmaker world modulate reset");
		return;
	}
	c.act.Run("mirv_filmmaker world modulate world %d %d %d quiet", r, g, b);
	c.act.Run("mirv_filmmaker world modulate props %d %d %d quiet", r, g, b);
	c.act.Run("mirv_filmmaker world modulate sunclouds %d %d %d quiet", r, g, b);
}

// One team's smoke colour: the chips, and the channel sliders while Custom is open.
void SmokeTeam(PanelCtx& c, Column& col, int team, const char* caption, const char* word, const std::string& name) {
	Session& s = Local();
	const int sel = SmokeIndex(name);
	// Anything that is not a named colour shows on the Custom chip; skipped while the sliders are open,
	// so a lagged value does not fight the drag.
	int rgb[3];
	if (sel == kSmokeCount && !s.smokeOpen[team] && ParseTriple(name, rgb))
		for (int j = 0; j < 3; ++j) s.smokeCustom[team][j] = rgb[j];
	ImGui::PushID(team);
	const int hit = Look::TintRow(col, "smoke", caption, kSmokeColours, kSmokeCount, sel, s.smokeCustom[team]);
	if (hit >= 0 && hit < kSmokeCount) {
		s.smokeOpen[team] = false;
		c.act.Run("mirv_colors smokes %s %s", word, kSmokeColours[hit].key);
	} else if (hit == kSmokeCount) {
		s.smokeOpen[team] = true;
	}
	if (s.smokeOpen[team]) {
		Look::SubHead(col, Fmt("%s %s", T("Custom"), caption));
		if (Look::Channels(col, "custom", s.smokeCustom[team]))
			c.act.Run("mirv_colors smokes %s %d %d %d", word, s.smokeCustom[team][0], s.smokeCustom[team][1], s.smokeCustom[team][2]);
	}
	ImGui::PopID();
}

// The colour words the summary shows (the data keys stay English).
const char* ShownWord(const std::string& key) {
	if (key.find(' ') != std::string::npos) return T("custom");
	static const char* const words[] = { TX("default"), TX("white"), TX("red"), TX("green"), TX("blue"), TX("yellow"), TX("magenta"),
		TX("cyan"), TX("black"), TX("crimson"), TX("amber"), TX("lime"), TX("azure"), TX("violet"), TX("mono"), TX("custom") };
	for (const char* w : words)
		if (key == w) return T(w);
	return key.c_str();
}

// ---------------------------------------------------------------------------------------------- world effects

const char* const kWarpNames[M::WarpModeCount] = { TX("Off"), TX("Little Planet"), TX("Inception"), TX("Rolling Horizon"), TX("World Wave"),
	TX("World Fold") };

int CurrentWarp(const M& m) {
	return m.warp.on ? std::clamp(m.warp.mode, 0, (int)M::WarpModeCount - 1) : (int)M::WarpOff;
}

// One slider row with a default notch + right/double-click reset (Wave-2A SliderSpec::hasDefault).
bool DefaultValueRow(Column& col, const CfgCam::SliderDef& d, float cur, float defVal, float& out, bool enabled = true) {
	float v = std::clamp(cur, d.min, d.max);
	SliderSpec spec;
	spec.min = d.min;
	spec.max = d.max;
	spec.step = CfgCam::StepOf(d.decimals);
	spec.fillFromZero = d.zeroFill;
	spec.hasDefault = true;
	spec.defaultValue = defVal;
	const char* text = (d.offAtZero && d.min == 0.0f && cur <= d.min) ? T("Off")
		: Fmt("%.*f%s", d.decimals, (double)cur, d.unit ? d.unit : "");
	const bool changed = SliderRow(d.id, col, T(d.label), v, spec, text, enabled);
	if (d.tip && *d.tip) Tooltip(T(d.tip));
	out = v;
	return changed;
}

// One World effects value: `mirv_filmmaker worldwarp set <key> <value>`.
void WarpRow(PanelCtx& c, Column& col, const CfgCam::SliderDef& d, const char* key, float cur, float defVal, bool enabled) {
	float v = cur;
	if (DefaultValueRow(col, d, cur, defVal, v, enabled))
		c.act.Run("mirv_filmmaker worldwarp set %s %.*f", key, d.decimals, (double)v);
}

// A World effects switch: `mirv_filmmaker worldwarp set <key> 0|1`.
void WarpSwitch(PanelCtx& c, Column& col, const char* id, const char* label, const char* key, bool on, const char* tip, bool enabled) {
	if (Look::SwitchPress(col, id, label, on, tip, enabled)) c.act.Run("mirv_filmmaker worldwarp set %s %d", key, on ? 0 : 1);
}

// The summary a disabled effect group carries, so a folded drawer says why it is idle.
const char* GroupNote(bool active) { return active ? nullptr : T("Off"); }

// 2-column preset selector using ButtonKind::Toggled (zero Primary CTA abuse; auto-drops to 1 col for long locales).
int WarpPresetGrid(Column& col, const char* id, const char* label, const char* const* labels, int n, int selected, const char* tip) {
	if (label && *label) {
		const Rect lr = col.Take(20.0f);
		CfgCam::RowCaption(lr, label, true);
		if (tip && *tip) {
			ImGui::ItemAdd(ImRect(lr.min, lr.max), ImGui::GetID(id));
			Tooltip(T(tip));
		}
	}
	float widest = 0.0f;
	for (int i = 0; i < n; ++i) widest = std::max(widest, ButtonWidth(labels[i]));
	const float avail = col.Right() - col.Left();
	const float gap = S(Metric::SpaceSm * 0.75f);
	int cols = 2;
	while (cols > 1 && (avail - gap * (float)(cols - 1)) / (float)cols < widest) --cols;
	const float cellW = (avail - gap * (float)(cols - 1)) / (float)cols;
	const int rows = (n + cols - 1) / cols;
	int clicked = -1;
	ImGui::PushID(id);
	for (int r = 0; r < rows; ++r) {
		const Rect row = col.Row(Surf().controlH);
		for (int k = 0; k < cols; ++k) {
			const int i = r * cols + k;
			if (i >= n) break;
			const float x = row.min.x + (cellW + gap) * (float)k;
			ImGui::PushID(i);
			if (Button("o", Rect(x, row.min.y, x + cellW, row.max.y), labels[i],
				i == selected ? ButtonKind::Toggled : ButtonKind::Plain, true))
				clicked = i;
			ImGui::PopID();
		}
	}
	ImGui::PopID();
	col.Gap(2.0f);
	return clicked;
}

} // namespace

// ---------------------------------------------------------------------------------------------- resets

void ResetParticles(PanelCtx& c) {
	static const char* const lines[] = {
		"mirv_filmmaker fx set impacts off quiet", "mirv_filmmaker fx set tracers off quiet",
		"mirv_filmmaker fx set weaponfx off quiet", "mirv_filmmaker fx set explosions off quiet",
		"mirv_filmmaker fx set bombfx off quiet", "mirv_filmmaker fx set molotov off quiet",
		"mirv_filmmaker fx set flashbang off quiet",
		"mirv_filmmaker fx moneyshot off", "mirv_filmmaker fx mollylights off",
		"mirv_filmmaker fx helights off", "mirv_filmmaker fx flashlights off",
		"mirv_filmmaker fx flashblind on", "mirv_filmmaker fx off quiet",
	};
	for (const char* l : lines) c.act.Run("%s", l);
}

void ResetAtmosphere(PanelCtx& c) {
	c.act.Run("mirv_colors smokes t default");
	c.act.Run("mirv_colors smokes ct default");
	c.act.Run("mirv_filmmaker world smoke appearance reset");
	c.act.Run("mirv_filmmaker world modulate reset");
	CloseAllPickers();
}

void ResetWorldWarp(PanelCtx& c) {
	Local().lastWarpMode = M::WarpOff;
	c.act.Run("mirv_filmmaker worldwarp reset");
}

bool ParticlesAtDefault(const M& m) {
	if (m.fxOn || m.moneyShot || !m.flashBlind || m.mollyLights || m.flashLights || m.heLights) return false;
	for (int i = 0; i < M::FxCategoryCount; ++i)
		if (m.fxMode[i] != M::FxOff) return false;
	return true;
}

bool SmokeLookAtDefault(const M& m) {
	const M d;
	auto eq = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
	return !m.smokeLook
		&& eq(m.smokeDensity, d.smokeDensity) && eq(m.smokeWispy, d.smokeWispy) && eq(m.smokeNoise, d.smokeNoise)
		&& eq(m.smokeScaleLow, d.smokeScaleLow) && eq(m.smokeStrengthLow, d.smokeStrengthLow)
		&& eq(m.smokeScaleHigh, d.smokeScaleHigh) && eq(m.smokeStrengthHigh, d.smokeStrengthHigh)
		&& eq(m.smokeSpeed, d.smokeSpeed) && eq(m.smokeBoil, d.smokeBoil) && eq(m.smokeRayStep, d.smokeRayStep)
		&& eq(m.smokeSpread, d.smokeSpread) && eq(m.smokeResolution, d.smokeResolution);
}

bool AtmosphereAtDefault(const M& m) {
	return m.smokeT == "default" && m.smokeCt == "default" && SmokeLookAtDefault(m) && !m.tintOn && m.tintStrength >= 0.999f;
}

bool WorldWarpAtDefault(const M& m) {
	return !m.warp.on && !m.warp.useSceneOrigin;
}

void ToggleParticles(PanelCtx& c) { c.act.Run("mirv_filmmaker fx %s quiet", c.m.effects.fxOn ? "off" : "on"); }

void ToggleWorldWarp(PanelCtx& c) {
	Session& s = Local();
	if (c.m.effects.warp.on) {
		s.lastWarpMode = CurrentWarp(c.m.effects);
		c.act.Run("mirv_filmmaker worldwarp off");
	} else if (s.lastWarpMode != M::WarpOff) {
		// Restore the previously chosen mode WITHOUT `preset` so tuned sliders stay intact (non-destructive A/B).
		c.act.Run("mirv_filmmaker worldwarp mode %s", M::WarpWord(s.lastWarpMode));
	} else {
		c.act.Run("mirv_filmmaker worldwarp mode littleplanet preset");
	}
}

// ---------------------------------------------------------------------------------------------- summaries

std::string ParticlesSummary(const M& m) {
	// "N of 12 custom": includes !flashBlind so the summary always agrees with ParticlesAtDefault().
	const bool on[] = {
		m.fxMode[M::Impacts] != M::FxOff, m.fxMode[M::Tracers] != M::FxOff, m.fxMode[M::WeaponFx] != M::FxOff, m.moneyShot,
		m.fxMode[M::Explosions] != M::FxOff, m.fxMode[M::BombFx] != M::FxOff, m.fxMode[M::Molotov] != M::FxOff,
		m.fxMode[M::Flashbang] != M::FxOff, !m.flashBlind, m.mollyLights, m.heLights, m.flashLights,
	};
	int custom = 0;
	for (bool b : on) custom += b ? 1 : 0;
	const std::string count = TF("{0} of {1} custom", custom, (int)(sizeof(on) / sizeof(on[0])));
	if (!m.fxOn) return custom > 0 ? (std::string(T("Off")) + kDot + count) : std::string(T("Off"));
	return count;
}

std::string AtmosphereSummary(const M& m) {
	if (AtmosphereAtDefault(m)) return T("Default");
	std::string s = (m.smokeT == "default" && m.smokeCt == "default") ? T("Smoke map default")
		: TF("Smoke {0} / {1}", ShownWord(m.smokeT), ShownWord(m.smokeCt));
	if (m.smokeLook) s += std::string(kDot) + T("custom shape");
	s += kDot;
	if (m.tintOn) {
		const int sel = TintIndex(m);
		const char* word = sel < kTintCount ? T(kWorldTints[sel].key) : T("custom");
		s += TF("tint {0} {1}%", word, Fmt("%d", (int)std::lround(m.tintStrength * 100.0f)));
	} else {
		s += T("tint off");
	}
	return s;
}

std::string WorldWarpSummary(const M& m) { return WarpName(CurrentWarp(m)); }

int WarpSettings(const M& m) {
	static const int groups[M::WarpModeCount] = { 0, 1, 2, 2, 3, 4 };
	return groups[CurrentWarp(m)];
}

const char* WarpName(int mode) { return T(kWarpNames[std::clamp(mode, 0, (int)M::WarpModeCount - 1)]); }

// ---------------------------------------------------------------------------------------------- particle packs

void ParticlesCard(PanelCtx& c, Column& col) {
	const M& m = c.m.effects;

	if (!m.fxOn) {
		if (NoticeBanner("fxoff", col, NoticeTone::Info, T("Particle packs"),
				T("Off keeps every effect at the CS2 default."), T("On"), ButtonKind::Primary))
			ToggleParticles(c);
	}

	if (Group(c, col, "config.effects.fx.gun", T("Gunfire"), true))
		for (const FxRowDef& d : kGunfire) FxCategoryRow(c, col, d);

	if (Group(c, col, "config.effects.fx.damage", T("Damage"), true))
		OnOffRow(c, col, "money", TX("Money on headshot"), m.moneyShot, "moneyshot", TX("Bursts money instead of the usual effect on headshot kills."));

	if (Group(c, col, "config.effects.fx.explosives", T("Explosives"), true)) {
		FxCategoryRow(c, col, { "explosions", TX("HE grenade"), M::Explosions, true,
			TX("The HE grenade blast. Modern is the MW-style pack; Off keeps the CS2 default.") });
		FxCategoryRow(c, col, { "bombfx", TX("Bomb (C4)"), M::BombFx, false, TX("The bomb detonation. Off keeps the CS2 default.") });
		FxCategoryRow(c, col, { "flashbang", TX("Flash grenade"), M::Flashbang, false,
			TX("On is the Modern Warfare 2019 flash: a white burst with sparks, debris and lingering smoke. "
			"Off keeps the CS2 default.") });
		OnOffRow(c, col, "flashblind", TX("Flash blindness"), m.flashBlind, "flashblind",
			TX("Off: flashbangs still go off but never blind anyone, so the burst can be filmed. "
			"On is the CS2 default."));
		FxCategoryRow(c, col, { "molotov", TX("Nade trails"), M::Molotov, false,
			TX("Smoke trails on thrown grenades. Molotov ground fire stays the CS2 default.") });
	}

	// Three independent switches: any combination works with native map lighting.
	if (Group(c, col, "config.effects.fx.lights", T("Dynamic lights"), true)) {
		if (Look::SwitchPress(col, "molly", TX("Molotov"), m.mollyLights, TX("Fire lighting on molotov and incendiary flames.")))
			c.act.Run("mirv_filmmaker fx mollylights %s", m.mollyLights ? "off" : "on");
		if (Look::SwitchPress(col, "flash", TX("Flashbang"), m.flashLights, TX("A brief burst of light when a flashbang detonates.")))
			c.act.Run("mirv_filmmaker fx flashlights %s", m.flashLights ? "off" : "on");
		if (Look::SwitchPress(col, "he", TX("HE grenade"), m.heLights, TX("A brief burst of light when an HE grenade detonates.")))
			c.act.Run("mirv_filmmaker fx helights %s", m.heLights ? "off" : "on");
	}

	// The one state the card cannot show as a value: the pack is on but still installing. Its row
	// stays when the line is empty, so nothing moves when it comes and goes.
	Look::Status(col, (m.fxOn && !m.fxReady) ? T("Effects are still loading.") : "", Edge::Recoil);
}

// ---------------------------------------------------------------------------------------------- atmosphere

void AtmosphereCard(PanelCtx& c, Column& col) {
	const M& m = c.m.effects;
	Session& s = Local();

	if (Group(c, col, "config.effects.atmos.smoke", T("Smoke"), true)) {
		SmokeTeam(c, col, 0, T("Terrorist"), "t", m.smokeT);
		SmokeTeam(c, col, 1, T("Counter-T"), "ct", m.smokeCt);
		const char* labels[1] = { T("Reset both") };
		const bool smokeDirty[1] = { m.smokeT != "default" || m.smokeCt != "default" };
		if (FitButtonRow(col, "bothteams", T("Both teams"), labels, 1, nullptr, smokeDirty) == 0) {
			s.smokeOpen[0] = s.smokeOpen[1] = false;
			c.act.Run("mirv_colors smokes t default");
			c.act.Run("mirv_colors smokes ct default");
		}
	}

	const char* shape = m.smokeLook ? (m.smokeLookReady ? T("Custom smoke appearance") : T("Custom smoke appearance not ready yet"))
		: T("Default smoke appearance");
	if (Group(c, col, "config.effects.atmos.look", T("Look"), true, shape)) {
		if (Look::SwitchPress(col, "custom", TX("Custom appearance"), m.smokeLook,
			TX("Adjusts the look of deployed smoke.")))
			c.act.Run("mirv_filmmaker world smoke appearance toggle");
		Look::Status(col, shape);
		const M def;
		const char* pre = "mirv_filmmaker world smoke appearance";
		auto row = [&](const char* id, const char* label, float lo, float hi, int dec, const char* unit, const char* tip, float cur,
			float defVal, const char* key) {
			const CfgCam::SliderDef d = { id, label, lo, hi, dec, unit, false, tip };
			float v = cur;
			if (DefaultValueRow(col, d, cur, defVal, v))
				c.act.Run("%s %s %.*f quiet", pre, key, dec, (double)v);
		};
		// Core shape controls stay upfront; detailed texture/motion/quality/volume sliders fold cleanly (<=1 tier).
		row("density", TX("Density"), 0, 20, 2, "", TX("How opaque the smoke looks. Default: 0.85."), m.smokeDensity, def.smokeDensity, "density");
		row("wispy", TX("Wispiness"), 0, 1, 2, "", TX("Shapes the smoke into wisps. Default: 0."), m.smokeWispy, def.smokeWispy, "wispy");

		bool& texOpen = c.Flag("config.effects.atmos.look.tex", false);
		if (SectionHeader("tex", col, T("TEXTURE"), texOpen, Fmt("%.2f", (double)m.smokeNoise))) c.ui.Touch();
		if (texOpen) {
			row("noise", TX("Noise amount"), 0, 3, 2, "", TX("How broken up the smoke looks. Default: 0.8."), m.smokeNoise, def.smokeNoise, "noise");
			row("scalelow", TX("Coarse detail"), 0.05f, 20, 2, "",
				TX("Higher makes the large shapes smaller. Default: 3."), m.smokeScaleLow, def.smokeScaleLow, "scale_low");
			row("strengthlow", TX("Coarse amount"), 0, 1, 2, "", TX("Strength of the large shapes. Default: 0.5."), m.smokeStrengthLow,
				def.smokeStrengthLow, "strength_low");
			row("scalehigh", TX("Fine detail"), 0.05f, 20, 2, "", TX("Higher makes the fine shapes smaller. Default: 7."), m.smokeScaleHigh,
				def.smokeScaleHigh, "scale_high");
			row("strengthhigh", TX("Fine amount"), 0, 1, 2, "", TX("Strength of the fine shapes. Default: 0.35."), m.smokeStrengthHigh,
				def.smokeStrengthHigh, "strength_high");
		}

		bool& motOpen = c.Flag("config.effects.atmos.look.motion", false);
		if (SectionHeader("motion", col, T("MOTION"), motOpen, Fmt("%.2f", (double)m.smokeSpeed))) c.ui.Touch();
		if (motOpen) {
			row("speed", TX("Animation speed"), 0, 10, 2, "", TX("How fast the smoke churns. 0 stops it. Default: 1.5."),
				m.smokeSpeed, def.smokeSpeed, "speed");
			row("boil", TX("Boiling"), -1, 1, 2, "", TX("Strength and direction of the rolling motion. Default: -0.3."), m.smokeBoil,
				def.smokeBoil, "boil");
		}

		bool& qualOpen = c.Flag("config.effects.atmos.look.qual", false);
		if (SectionHeader("qual", col, T("QUALITY"), qualOpen, Fmt("%.2f", (double)m.smokeRayStep))) c.ui.Touch();
		if (qualOpen) {
			row("raystep", TX("Detail##smoke"), 0.5f, 20, 2, "",
				TX("Smaller looks finer but is slower. Default: 6."), m.smokeRayStep, def.smokeRayStep, "ray_step");
		}

		const int n = (int)std::lround(m.smokeResolution);
		bool& volOpen = c.Flag("config.effects.atmos.look.vol", false);
		if (SectionHeader("vol", col, T("VOLUME"), volOpen, Fmt("%.2fx", (double)m.smokeSpread))) c.ui.Touch();
		if (volOpen) {
			row("spread", TX("Spread"), 0.25f, 2, 2, "x", TX("Scales the cloud. 1 is the normal size. Applies to smoke already out."),
				m.smokeSpread, def.smokeSpread, "spread");
			row("voxel", TX("Cell size"), 2.5f, 320, 1, "u",
				TX("Larger cells make coarser smoke; changes with Smoothness. Default: 20 units."),
				m.smokeVoxelSize, def.smokeVoxelSize, "voxel_size");
			row("resolution", TX("Smoothness##smoke"), 4, 64, 0, "",
				TX("Cells along each side of the smoke. More makes a smoother cloud. Default: 32."), m.smokeResolution,
				def.smokeResolution, "resolution");
			Look::Status(col, TF("{0} x {0} x {0} = {1} rendered cells", n, n * n * n));
		}
		col.Gap(Metric::SpaceXs);
		const char* labels[1] = { T("Reset appearance") };
		const bool appDirty[1] = { !SmokeLookAtDefault(m) };
		if (FitButtonRow(col, "appreset", T("Appearance"), labels, 1, nullptr, appDirty) == 0)
			c.act.Run("mirv_filmmaker world smoke appearance reset");
	}

	if (Group(c, col, "config.effects.atmos.tint", T("World tint"), true)) {
		const int sel = TintIndex(m);
		if (sel == kTintCount && !s.tintOpen)
			for (int j = 0; j < 3; ++j) s.tintCustom[j] = m.tintRgb[j];
		const int hit = Look::TintRow(col, "tint", T("Tint"), kWorldTints, kTintCount, sel, s.tintCustom);
		if (hit >= 0 && hit < kTintCount) {
			s.tintOpen = false;
			const uint32_t rgb = kWorldTints[hit].rgb;
			ApplyWorldTint(c, R(rgb), G(rgb), B(rgb));
		} else if (hit == kTintCount) {
			s.tintOpen = true;
		}
		if (s.tintOpen) {
			Look::SubHead(col, Fmt("%s %s", T("Custom"), T("World tint")));
			if (Look::Channels(col, "tintcustom", s.tintCustom)) ApplyWorldTint(c, s.tintCustom[0], s.tintCustom[1], s.tintCustom[2]);
		}
		{
			const CfgCam::SliderDef sd = { "strength", TX("Tint strength"), 0, 1, 2, "", false,
				TX("Blends between the map\xE2\x80\x99s own colours (0) and the full tint (1).") };
			float v = m.tintStrength;
			if (DefaultValueRow(col, sd, m.tintStrength, 1.0f, v, m.tintOn))
				c.act.Run("mirv_filmmaker world modulate strength %.2f quiet", (double)v);
		}
		// Ties the world tint to the sun's tint for one coherent grade.
		const char* labels[2] = { T("Match sun"), T("Reset tint") };
		const bool gradeEn[2] = { true, m.tintOn || m.tintStrength < 0.999f };
		const int press = FitButtonRow(col, "grade", T("Grade"), labels, 2, nullptr, gradeEn);
		if (press == 0) {
			for (int j = 0; j < 3; ++j) s.tintCustom[j] = std::clamp(m.sunTint[j], 0, 255);
			ApplyWorldTint(c, s.tintCustom[0], s.tintCustom[1], s.tintCustom[2]);
		} else if (press == 1) {
			s.tintOpen = false;
			c.act.Run("mirv_filmmaker world modulate reset");
		}
	}
}

// ---------------------------------------------------------------------------------------------- world effects

void WorldWarpCard(PanelCtx& c, Column& col) {
	const M& m = c.m.effects;
	const M::WorldWarp& w = m.warp;
	const M::WorldWarp def;
	const int mode = CurrentWarp(m);
	if (mode != M::WarpOff) Local().lastWarpMode = mode;

	if (Group(c, col, "config.effects.ww.preset", T("World preset"), true)) {
		const char* names[M::WarpModeCount];
		for (int i = 0; i < M::WarpModeCount; ++i) names[i] = T(kWarpNames[i]);
		const int pick = WarpPresetGrid(col, "preset", T("World preset"), names, M::WarpModeCount, mode,
			TX("Little Planet wraps the map into a small globe. Inception and Rolling Horizon curve the far street up or down. "
			"World Wave rolls a bend across the map. World Fold lifts one side overhead."));
		if (pick >= 0 && pick != mode) {
			if (pick == M::WarpOff) c.act.Run("mirv_filmmaker worldwarp off");
			else c.act.Run("mirv_filmmaker worldwarp mode %s preset", M::WarpWord(pick));
		}
	}

	const bool planet = mode == M::LittlePlanet;
	if (Group(c, col, "config.effects.ww.planet", T("Little Planet"), false, GroupNote(planet))) {
		WarpRow(c, col, { "radius", TX("Planet size"), 300, 4000, 0, "u", false,
			TX("Radius of the ball you stand on. Smaller brings the edge of the world closer.") }, "planetRadius", w.planetRadius, def.planetRadius, planet);
		WarpRow(c, col, { "flat", TX("Flat zone"), 0, 1500, 0, "u", false, TX("Distance around the subject kept flat before the bend begins.") },
			"planetFlatRadius", w.planetFlatRadius, def.planetFlatRadius, planet);
	}

	const bool horizon = mode == M::Inception || mode == M::RollingHorizon;
	if (Group(c, col, "config.effects.ww.horizon", T("Rolling Horizon"), false, GroupNote(horizon))) {
		const float defBend = mode == M::Inception ? 1.35f : 0.75f;
		const float defFlat = mode == M::Inception ? 320.0f : 300.0f;
		const float defCurve = mode == M::Inception ? 2.15f : 2.0f;
		WarpRow(c, col, { "bend", TX("Horizon bend"), -2, 2, 2, "", false,
			TX("Positive bends the far street upward (Inception); negative curves it downward over a horizon."), true },
			"horizonBend", w.horizonBend, defBend, horizon);
		WarpRow(c, col, { "flat", TX("Flat zone"), 0, 2000, 0, "u", false, TX("Distance around the subject kept flat before the bend begins.") },
			"horizonFlatRadius", w.horizonFlatRadius, defFlat, horizon);
		WarpRow(c, col, { "curve", TX("Curve steepness"), 1.2f, 3, 2, "", false, TX("How sharply the bend rises with distance.") },
			"horizonCurve", w.horizonCurve, defCurve, horizon);
	}

	const bool wave = mode == M::WorldWave;
	if (Group(c, col, "config.effects.ww.wave", T("World Wave"), false, GroupNote(wave))) {
		WarpRow(c, col, { "height", TX("Wave height"), 0, 500, 0, "u", false, TX("Vertical height of the rolling bend across the map.") },
			"waveHeight", w.waveHeight, def.waveHeight, wave);
		WarpRow(c, col, { "length", TX("Wavelength"), 80, 3000, 0, "u", false, TX("World distance between wave crests.") },
			"waveLength", w.waveLength, def.waveLength, wave);
		WarpRow(c, col, { "speed", TX("Wave speed"), -15, 15, 1, "", false, TX("How fast the wave rolls across the map (synced to demo time)."), true },
			"waveSpeed", w.waveSpeed, def.waveSpeed, wave);
		WarpRow(c, col, { "dir", TX("Direction"), 0, 360, 0, kDeg, false, TX("Compass direction the wave travels along.") },
			"waveDirection", w.waveDirection, def.waveDirection, wave);
		WarpSwitch(c, col, "radial", TX("Radial ripple"), "waveRadial", w.waveRadial,
			TX("On: ripples expand outward in rings from the origin. Off: travels along Direction."), wave);
		WarpRow(c, col, { "calm", TX("Stable near camera"), 0, 1000, 0, "u", false,
			TX("Keeps the ground right next to the camera calm before the wave builds.") }, "waveFlatRadius", w.waveFlatRadius, def.waveFlatRadius, wave);
	}

	const bool fold = mode == M::WorldFold;
	if (Group(c, col, "config.effects.ww.fold", T("World Fold"), false, GroupNote(fold))) {
		WarpRow(c, col, { "angle", TX("Fold angle"), -180, 180, 0, kDeg, false,
			TX("Lifts one side of the scene around the hinge axis. Around 90\xC2\xB0 brings a row of buildings overhead."), true },
			"foldAngle", w.foldAngle, 78.0f, fold);
		WarpRow(c, col, { "yaw", TX("Axis direction"), 0, 360, 0, kDeg, false, TX("Compass orientation of the fold hinge line.") },
			"foldAxisYaw", w.foldAxisYaw, def.foldAxisYaw, fold);
		WarpRow(c, col, { "offset", TX("Axis distance"), -2000, 2000, 0, "u", false, TX("Slides the fold hinge forward or back across the street."), true },
			"foldOffset", w.foldOffset, def.foldOffset, fold);
		WarpRow(c, col, { "soft", TX("Hinge softness"), 0, 2000, 0, "u", false, TX("How smoothly the ground curves into the lifted wall.") },
			"foldSoftness", w.foldSoftness, def.foldSoftness, fold);
		WarpSwitch(c, col, "flip", TX("Flip lifted side"), "foldFlipSide", w.foldFlipSide, TX("Lifts the opposite side of the hinge axis."), fold);
	}

	// Where the bend stands: a pinned spot, or placed by itself (WorldWarpMath.h BendAnchor).
	const bool origin = mode != M::WarpOff;
	const bool walksAlong = planet || horizon;
	if (Group(c, col, "config.effects.ww.origin", T("Scene origin"), false, GroupNote(origin))) {
		const char* labels[2] = { T("Place at camera"), T("Auto") };
		const bool enabled[2] = { origin, origin && w.useSceneOrigin };
		const int press = FitButtonRow(col, "origin", T("Origin"), labels, 2, nullptr, enabled);
		if (press == 0) c.act.Run("mirv_filmmaker worldwarp origin camera");
		else if (press == 1) c.act.Run("mirv_filmmaker worldwarp origin clear");
		Look::Status(col, w.useSceneOrigin
			? TF("Pinned in scene at ({0}, {1}, {2})", (int)std::lround(w.origin[0]), (int)std::lround(w.origin[1]), (int)std::lround(w.origin[2]))
			: walksAlong ? T("Walks along with the player you watch.") : T("Stays where you switched it on."), Ink::Faint);
	}
}

} // namespace Fx
} // namespace Ui
} // namespace Filmmaker
