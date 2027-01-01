#pragma once

// Config › Look: the rows and the Environment plumbing the section's cards share, and the card bodies
// themselves. The section (LookSection.cpp) owns the list, the head, the status and the footer; the
// bodies live in LookCards.cpp (Presets, Ray Tracing, Color & lens, Fog, Weather), LookWorld.cpp
// (native CS2 skybox/orientation/clouds/sun/exposure helpers embedded inside Ray Tracing) and
// LookEventFx.cpp (Event FX). The plumbing is LookUi.cpp.
//
// Ported from Panorama/ConfigHudEnvironmentNavJs.h (the climate table, the card switches, the reset
// runner), ConfigHudClimateJs.h, ConfigHudEnvironmentTabJs.h, ConfigHudEnvironmentStateJs.h,
// ConfigHudLightingTabJs.h, ConfigHudWeatherSkyTabJs.h and ConfigHudEventFxJs.h. Every console line
// is the one the Panorama script sent, in the same order.
//
// Built from the shared widgets and the Config › Camera rows (ConfigCameraUi.h). The controls the
// shared set does not have yet (a colour row with channel sliders, a tint row, a confirm notice) are
// written in LookUi.cpp.
//
// Engine-free.

#include "ConfigCameraUi.h"

#include "../Model/LookModel.h"

#include <string>
#include <utility>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Look {

using M = LookModel;

constexpr const char* kDeg = "\xC2\xB0";
constexpr const char* kDot = " \xC2\xB7 ";
constexpr const char* kChoose = TX("Choose\xE2\x80\xA6");

// ---------------------------------------------------------------------------------------------- numbers

// A number the way the Panorama script printed it: quantised to `decimals`, trailing zeros dropped
// ("0.35", "2", "15.25"). In the frame's ring.
const char* NumQ(float v, int decimals);
// A stored value (a memo, a held value, a default): up to six significant digits, like JS's toString.
const char* NumG(float v);

// ---------------------------------------------------------------------------------------------- values

enum class Format : uint8_t { Number, Clock };

// One climate value: its range, how it reads and the tip it carries (the Panorama CLD table).
struct Def {
	int key;               // LookModel::Key
	const char* label;     // English; T() at draw
	float min, max;
	int decimals;
	const char* unit;
	bool offAtZero;
	const char* tip;
	Format format = Format::Number;
};
const Def& DefOf(int key);

// ---------------------------------------------------------------------------------------------- commands

// Queues `mirv_filmmaker environment <text>`.
void Env(PanelCtx& c, const char* fmt, ...) IM_FMTARGS(2);

// What a click has already written: the model mirrors a frame later, so a decision about the renderer
// has to count the pending writes (Panorama's `just`). Keys are climate keys, plus "weatherType",
// "exposure", "tintR", "tintG" and "tintB".
struct Just {
	std::vector<std::pair<std::string, float>> keys;
	void Set(const char* key, float v);
	bool Has(const char* key, float& v) const;
};

bool AnyPassOn(const M& m, const Just* just);
// Enable the renderer in response to an edit, never by opening the panel.
void EnsureEnabled(PanelCtx& c);
// The other half: switching the last pass off releases the renderer.
void ReleaseIfIdle(PanelCtx& c, const Just* just);

// ---------------------------------------------------------------------------------------------- rows

// A climate value row (`cs`): the range, unit and tip come from DefOf. Sends the same lines the
// Panorama slider did: enable the renderer, relighting for lighting keys, sky for the sun keys, then
// `climate <key> <value>`. Right-click / double-click track resets to the shipped default.
bool Clim(PanelCtx& c, Column& col, int key, bool enabled = true);
// A value row of its own (any range) showing cur; returns true with the dragged value in out.
bool ValueRow(Column& col, const char* id, const Def& d, float cur, float& out, bool enabled = true,
	bool hasDefault = false, float defaultValue = 0.0f);
// A climate switch (`cw`): on enables the renderer, off releases it when nothing else is on.
bool ClimSwitch(PanelCtx& c, Column& col, const char* id, const char* label, int key, const char* tip);
// A Lighting switch (`lw`): keeps dynamic lighting on, never releases the renderer.
// A switch row that only reports the press (the caller queues the lines).
bool SwitchPress(Column& col, const char* id, const char* label, bool on, const char* tip, bool enabled = true);
// A colour: a bar showing it with its hex code; pressing it opens three channel sliders under it. cur
// and out are 0..scale. Returns true when a channel moved, with the colour in out.
bool Colour(Column& col, const char* id, const char* label, const float cur[3], float scale, float out[3],
	const char* tip = nullptr);
// The channel sliders alone, 0..255 (the CS2 tints' custom colour). Returns true when one moved.
bool Channels(Column& col, const char* id, int rgb[3]);
// A small heading inside a group (Panorama's subHead).
void SubHead(Column& col, const char* title);
// A stateful line (a status, a count, a reason something is unavailable). An empty text keeps its
// row, so a line that comes and goes moves nothing under the pointer.
void Status(Column& col, const char* text, ImU32 color = Ink::Muted);
// A dropdown of one-shot actions ("Starting looks"): it shows "Choose…" and returns the picked index.
int ActionPick(Column& col, const char* id, const char* label, const char* const* names, int n, const char* tip = nullptr);
// Buttons sharing one row after a label; returns the pressed index, -1 otherwise. on[] marks lit ones.
int ButtonRow(Column& col, const char* id, const char* label, const char* const* labels, int n, const bool* on = nullptr,
	const bool* enabled = nullptr, const char* const* tips = nullptr);
// A tint swatch row: the named chips (the first is Default), then Custom. Returns the clicked index
// (n is Custom), -1 otherwise. selected: an index, n for Custom.
struct Tint { const char* key; uint32_t rgb; const char* name; }; // name: English, T() at draw
int TintRow(Column& col, const char* id, const char* label, const Tint* tints, int n, int selected, const int custom[3]);

// ---------------------------------------------------------------------------------------------- session

// What only lives for this game session, like the Panorama closures' variables: the pass switches'
// memos, the weather memo, the picker latches. Not saved with the shell.
struct Session {
	// pass memo (Fog), as the card switch remembers it
	bool fogMemo = false; float fogVals[2] = {};
	float groundFogMemo = 0.0f;
	// Color & lens A/B memo
	bool colorMemo = false;
	float colorGradeVals[6] = {}; // bloom, vignette, grain, chromatic, saturation, contrast
	float colorExposure = 1.0f;
	float colorTint[3] = { 1.0f, 1.0f, 1.0f };
	// Lossless Global Environment A/B bypass
	bool envBypassed = false;
	bool envBypassPrevClimate = false;
	// Ray Tracing's last active engine mode (so toggling the master switch Off -> On restores it)
	std::string lastRtEngine = "full";
	// Weather's switch
	bool weatherMemo = false;
	std::string weatherMemoType;
	float weatherMemoVals[6] = {}; // snow sand tumbleweeds wet puddles storm
	bool weatherArmed = false;
	float windDirection = 0.0f;
	// The scene preset's typed name.
	char presetName[49] = {};
	bool presetNameSeeded = false;
	char presetFilter[49] = {};
	// The saved preset whose Delete was pressed once; the second press deletes it.
	std::string deleteArmed;
	// Native CS2 Sun & exposure custom tint (used when Ray Tracing is Off)
	bool sunCustomOpen = false;
	int sunCustom[3] = { 255, 180, 120 };
	// Skybox & clouds (embedded in Ray Tracing > Sky & HDRI)
	int skyTintActive = 0;         // 0 default, 1.. named, kSkyTintCustom custom
	float skyTintBrightness = 255.0f;
	int skyTintCustom[3] = { 255, 200, 150 };
	bool skyCustomOpen = false;
	int cloudCustom[3] = { 200, 120, 90 };
	bool cloudCustomOpen = false;
	bool cloudsHidden = false;
	float cloudDensityBeforeHide = 1.0f;
	std::string skyPendingDelete;
	// Transient destructive confirmations (never persisted in ShellState)
	bool resetArmed = false;
	bool fxResetArmed = false;
	int eventFxDeleteArmed = 0;    // preset id armed for deletion, 0 = none
};
Session& Local();

// ---------------------------------------------------------------------------------------------- resets

// Each card's Reset: the same lines the Panorama header chip ran, in the same order (the climate
// cards run the shared runner's phases: off, defaults, off again, then the after-hook that settles
// the renderer).
void ResetRayTracing(PanelCtx& c);
void ResetFog(PanelCtx& c);
void ResetLooks(PanelCtx& c);
void ResetWeather(PanelCtx& c);
void ResetSunExposure(PanelCtx& c);
void ResetSkyboxClouds(PanelCtx& c);
void ResetEventFx(PanelCtx& c);
// The footer's RESET LOOK: the whole tab, and the local state the commands do not mirror.
void ResetAll(PanelCtx& c);

// ---------------------------------------------------------------------------------------------- the pass switches

// A card whose switch bypasses its pass: Fog.
enum class Pass : uint8_t { Fog };
bool PassOn(const M& m, Pass p);
// Pressed from the list or the head.
void PassToggle(PanelCtx& c, Pass p);

// Color & lens A/B switch: bypasses grade + exposure + tint non-destructively and restores on toggle.
bool ColorOn(const M& m);
bool ColorCanToggle(const M& m);
void ColorToggle(PanelCtx& c);

// Lossless Global Environment A/B bypass (memoizes climate.enabled so restoring never wakes dormant climate passes).
bool EnvBypassCanToggle(const M& m);
void EnvBypassToggle(PanelCtx& c);

// Whether any Look card (Environment, CS2 World, Event FX, objects) has non-default state worth guarding before ResetAll.
bool AnyLookModified(const M& m);

// Weather: the card switch covers the particles and the ground.
bool WeatherOn(const M& m);
void WeatherToggle(PanelCtx& c);
// Picks a weather by its command word and opens that weather's group.
void ChooseWeather(PanelCtx& c, const char* word);

// ---------------------------------------------------------------------------------------------- card bodies

void PresetsCard(PanelCtx& c, Column& col);
void ColorCard(PanelCtx& c, Column& col);
void FogCard(PanelCtx& c, Column& col);
void WeatherCard(PanelCtx& c, Column& col);
void EventFxCard(PanelCtx& c, Column& col);

// Consolidated native CS2 world helpers rendered inside RayTracingCard tabs (LookWorld.cpp).
void RtWorldSkyboxLibraryRows(PanelCtx& c, Column& col);
void RtWorldSkyOrientTintRows(PanelCtx& c, Column& col, bool rtActive);
void RtWorldNativeCloudsRows(PanelCtx& c, Column& col);
void RtWorldNativeSunRows(PanelCtx& c, Column& col);
void RtWorldNativeExposureRows(PanelCtx& c, Column& col);
const char* ActiveSkyLabel(const M& m);

// The summaries the list and the head read, translated.
std::string PresetsSummary(const M& m);
std::string LooksSummary(const M& m);   // the Color & lens card
std::string FogSummary(const M& m);
std::string WeatherSummary(const M& m);
std::string EventFxSummary(const M& m);

// The ids of the groups a weather pick opens (General, Rain, Snow, Sand, Storm).
extern const char* const kWeatherGroups[5];
constexpr int kSkyTintCustom = 100;

} // namespace Look
} // namespace Ui
} // namespace Filmmaker
