#pragma once

// Shared pieces of the Render section's files (RenderSection.cpp, RenderRangeCamera.cpp,
// RenderPasses.cpp, RenderOutput.cpp): the words and numbers every part prints the same way, the job's
// derived readout, and the few widgets the shared set (UiWidgets.h) does not have yet: a text field, a
// radio row, a cell, a check cell, a chip, a progress bar and wrapped text in any font.
//
// Engine-free.

#include "../UiSection.h"
#include "../UiShell.h"

#include <imgui.h>

#include <cstdint>
#include <string>

namespace Filmmaker {
namespace Ui {
namespace RenderParts {

// ------------------------------------------------------------------------------------------ words

// (Not "Tone": UiTheme.h has a Tone namespace of fixed hues.)
enum class Mood : uint8_t { Plain, Ok, Bad, Warn, Faint, Live };
ImU32 ToneInk(Mood t);

// T() for a key that carries a "##" disambiguator ("Key##chroma key pass"): the text before it.
const char* Td(const char* key);
// {0} replaced by n: one or many (the feature's own "{0} key" / "{0} keys" pairs).
const char* Plural(int n, const char* oneKey, const char* manyKey);
// A number as text for TF's string arguments.
const char* Str(int v);
// 12,345
const char* Digits(long long v);
// m:ss from demo ticks.
const char* ClockTicks(int ticks, double tickRate);
// "1m 4.0s" or "4.0s".
const char* Duration(double seconds);
// Mirrors RenderOutput::SanitizeProjectName for live UI preview (engine-free).
std::string SanitizeTakePreview(const std::string& raw);
// Joins a root directory and child subfolder with '\'.
std::string JoinPath(const std::string& dir, const std::string& child);
// The last keep bytes of a path with a leading ellipsis (a path in a sentence).
std::string TailPath(const std::string& path, size_t keep);
// ASCII lower case in the frame's ring (names inside a sentence).
const char* LowerAscii(const char* s);
// A format token as capitals ("mp4" -> "MP4") in the frame's ring.
const char* UpperAscii(const char* s);
// "2026-10-24T11:17:16" as "Oct 24, 11:17".
const char* WhenText(const std::string& iso);
// The dot colour of a team's players (Tone::Team); dead players are dimmer.
ImU32 TeamInk(int team, bool alive);

constexpr int kRangeModes = 5;
extern const char* const kRangeTokens[kRangeModes];
const char* RangeLabel(int mode);
const char* RangeTip(int mode);

constexpr int kCameraSources = 6;
extern const char* const kCameraTokens[kCameraSources];
const char* CameraLabel(int source);
const char* CameraHint(int source);

constexpr int kPassTypes = 5;
constexpr int kPassElements = 6;
const char* PassTypeToken(int i);
const char* PassTypeLabel(int i);
const char* PassElementToken(int i);
const char* PassElementLabel(int i);
const char* PassElementDesc(int i);
// Mirrors PassAllowed (RenderPassPlan.h): the isolated groups take Key and Matte, the others Beauty.
bool PassAllowed(int type, int element);
int PassTypeIndex(const std::string& token);
int PassElementIndex(const std::string& token);

// ------------------------------------------------------------------------------------- the job

// What the job's readout, its head, its status line and its Start button say, from the model.
struct JobView {
	bool ticksOk = false;
	int start = 0;
	int endExcl = 0;
	int ticks = 0;
	int frames = 0;
	bool canStart = false;
	bool queueFull = false;
	bool blenderActive = false;
	bool hidesEditor = false;
	bool missingMattePick = false;
	bool folderInvalid = false;   // syntax error or missing drive root (blocks start)
	bool folderMissingDir = false;// directory does not exist on disk yet (warning)

	std::string range, length, framesText, camera, passes, format, folder;
	bool rangeBad = false, passesBad = false, formatBad = false, folderBad = false;

	std::string status;       // "Ready to render", "RENDERING  42%", "Render FAILED", "2 problems — cannot start"
	Mood statusTone = Mood::Ok;
	std::string problem;      // the line under the status
	Mood problemTone = Mood::Faint;
};
JobView MakeJobView(const Model& m);

// -------------------------------------------------------------------------------------- widgets

// Wrapped text in any font role inside the column (NoteRow only does Small).
void WrapText(Column& col, FontRole role, const char* text, ImU32 color);

// A small caption row ("BACKGROUND COLOUR") inside a group.
void SubCaption(Column& col, const char* text);

// A readout: a faint caption over a value. A value wider than the row wraps, or is shortened with a
// middle ellipsis when it is a path (ellipsize) with a full-value hover tooltip. tabular uses FontRole::Num.
void Readout(Column& col, const char* caption, const char* value, ImU32 color, bool ellipsize = false,
	bool tabular = false);

// A path readout with 1-click Open folder (when openPath callback is available) and 0px-shift Copy button.
void PathReadoutRow(Column& col, const char* id, const char* caption, const std::string& path,
	ImU32 color, void (*openPath)(const char*), bool allowOpen = true);

// A bar from 0 to 1 with a text at its right (3-arg wrapper delegating to Ui::ProgressBarRow).
void ProgressRow(Column& col, float fraction, const char* text);

// One choice of a list: a radio mark, a title and a line under it. warnSub draws the line as a
// warning (the reason the choice cannot be used yet). Returns true when pressed.
bool RadioRow(const char* id, Column& col, const char* title, const char* sub, bool on, bool warnSub);

// A tile with one or two centred lines (the format grid). Returns true when pressed.
bool CellButton(const char* id, const Rect& r, const char* line1, const char* line2, bool on, bool enabled = true);

// A checkbox cell of the pass matrix; live marks the cell the camera view shows. True when pressed.
bool CheckCell(const char* id, const Rect& r, bool on, bool live);

// A pill: a pass in the live strip, a player in the matte roster. dot (non-zero) draws a coloured
// dot before the label. True when pressed.
bool Chip(const char* id, const Rect& r, const char* label, bool on, bool enabled, ImU32 dot = 0, bool ellipsize = false);
float ChipWidth(const char* label, bool dot);

// A swatch button (the key colour).
bool Swatch(const char* id, const Rect& r, ImU32 colour, const char* label, bool on, bool enabled);

// A one-line text field: click, type, Enter commits, Esc leaves. shown is the committed value (drawn
// while the field is not being edited). Returns true on Enter and writes the typed text to out.
// A disabled field only draws shown.
bool TextField(const char* id, const Rect& r, const char* shown, const char* hint, bool numeric, bool enabled,
	std::string& out);

// A row's label column width (the same rule as the shared rows).
float LabelWidth(const char* label);

// A pick-one choice that stays one row when the labels fit and wraps to two rows when they do not
// (fit beats alignment). value is the chosen index; returns true when a different one was picked.
bool ChoiceRow(const char* id, Column& col, const char* label, const char* const* labels, int n, int& value,
	bool enabled = true);

// ------------------------------------------------------------------------------ group drawers
// Each draws one group of the inspector (RenderRangeCamera.cpp, RenderPasses.cpp, RenderOutput.cpp).

struct Local {
	// UI-only state that must not be saved with the shell (it is about this session, not the user).
	bool rangeRestored = false;     // the remembered range mode was applied once
	bool everSpectated = false;     // a player has been watched since a demo loaded
	bool viewOn = false;            // the Passes "View" switch
	bool fpsCustom = false;         // the Custom frame rate field is the answer
	bool qualityBitrate = false;    // the Bitrate field is the answer
	int blockedRange = -1;          // a range mode that was refused, until the mode changes
	int blockedRangeAt = -1;        // the range mode when it was refused
	int blockedCamera = -1;
	int blockedCameraAt = -1;
	bool soundDragged = false;      // the volume changed and its chime has not played yet
	int useIndex = -1;              // the take whose Use was pressed ("Loaded" for a moment)
	float useAt = -100.0f;

	// Transient session state (never persisted in ShellState):
	bool cancelRequested = false;
	double jobStartTime = -1.0;
	bool blenderCancelRequested = false;
	double blenderStartTime = -1.0;
	bool queueClearArmed = false;
	double queueClearArmedAt = -100.0;
	bool passesIsoOpen = false;
	bool passesIsoTouched = false;
	bool blenderQualityOpen = false;
	std::string fpsError;
	std::string bitrateError;
};

void JobGroup(PanelCtx& c, Column& col, const JobView& job);
void RangeGroup(PanelCtx& c, Column& col, Local& local, const JobView& job);
void CameraGroup(PanelCtx& c, Column& col, Local& local);
void PassesGroup(PanelCtx& c, Column& col, Local& local);
void HudGroup(PanelCtx& c, Column& col);
void MatteGroup(PanelCtx& c, Column& col);
void KeyingGroup(PanelCtx& c, Column& col);
void DestinationGroup(PanelCtx& c, Column& col);
void PictureGroup(PanelCtx& c, Column& col, Local& local);
void EncodingGroup(PanelCtx& c, Column& col, Local& local);
void ExtrasGroup(PanelCtx& c, Column& col);
void KillFeedGroup(PanelCtx& c, Column& col);
void BlenderGroup(PanelCtx& c, Column& col, Local& local);
void WhenEndsGroup(PanelCtx& c, Column& col, Local& local);

} // namespace RenderParts
} // namespace Ui
} // namespace Filmmaker
