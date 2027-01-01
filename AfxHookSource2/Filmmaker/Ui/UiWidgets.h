#pragma once

// The CS2 native UI's widget set. Every panel in both layouts is built from these, so a switch, a
// slider row or a list row looks and behaves the same wherever it is drawn. Widgets take an explicit
// rect in client px (panels lay rows out with Column) and use ImGui only for ids, hit testing,
// keyboard focus and text input; the paint is UiDraw's.
//
// The current layout's Surface and the current workspace's Accent come from Scope, which the shell
// sets around each panel.
//
// Engine-free.

#include "UiDraw.h"

#include <imgui.h>

#include <cstdint>

namespace Filmmaker {
namespace Ui {

// What the widgets draw with: set by the shell for the layout, and per panel for its workspace.
struct Scope {
	Layout layout = Layout::Studio;
	Workspace workspace = Workspace::Camera;
	bool reducedMotion = false;
};
void SetScope(const Scope& scope);
const Scope& CurrentScope();
inline const Surface& Surf() { return SurfaceFor(CurrentScope().layout); }
inline const Accent& Acc() { return AccentFor(CurrentScope().workspace); }

// Seconds since the last frame (the host sets it; tweens use it).
void SetFrameTime(float dt);

// A value that moves toward target over duration seconds (ease-out), kept per id in the current
// window. Collapses to target with reduced motion.
float Tween(ImGuiID id, float target, float duration);

// A vertical stack of rows inside a panel area, scrolled by scrollY. Rows are full width minus the
// panel padding unless a row asks for the bare width.
//
// A Column also keeps its rows' label column: every labelled row in it starts its control at the same
// x, the widest label the column drew last frame (at least Metric::LabelW), so sliders, segments and
// dropdowns line up down the panel (each section Group keeps its own, LabelScope). A label too long for that (over ~42% of the width) keeps its
// own wider column instead of squeezing every row (fit beats alignment). Columns nest: rows use the
// innermost one that is alive.
class Column {
public:
	Column(const Rect& area, float scrollY = 0.0f, float padX = Metric::PadX);
	~Column();
	Column(const Column&) = delete;
	Column& operator=(const Column&) = delete;
	Rect Row(float h = Metric::RowH, bool bare = false); // next row, then the row gap
	Rect Take(float h, bool bare = false);               // next rect with no gap after it
	void Gap(float h);
	float Y() const { return m_y; }
	float Used() const { return m_y - m_top; }            // content height so far (unscrolled)
	const Rect& Area() const { return m_area; }
	float Left() const { return m_area.min.x + m_pad; }
	float Right() const { return m_area.max.x - m_pad; }
	float LabelWidth(const char* label);                  // this column's label column for a row with label
	// Starts a new label column for the rows that follow (a section Group calls it with its id): they
	// line up with each other, not with the rows before, so a group that opens moves no other group.
	void LabelScope(const char* id);
private:
	Rect m_area;
	float m_top, m_y, m_pad;
	ImGuiStorage* m_store = nullptr;
	ImGuiID m_labelId = 0;
	float m_labelPrev = 0.0f, m_labelMax = 0.0f;          // unscaled px: last frame's widest label, this frame's
	Column* m_outer = nullptr;
};

// The label column of a labelled row (label, then a control): the innermost live Column's shared one,
// or the label's own width (at least Metric::LabelW) outside any Column. 0 for no label.
float RowLabelWidth(const char* label);

// A scrolled area: wheel when hovered, a thin thumb when the content is taller than the area. Begin
// pushes a clip rect and returns the scroll offset to lay out with; End takes the content height the
// layout used and pops the clip.
float BeginScroll(const char* id, const Rect& area);
void EndScroll(const char* id, const Rect& area, float contentH);

// A floating window of the user's own size and place (Viewfinder's map view and node graph): kept in
// 1080p units, so the global UI scale changes its text but not the room the user gave it.
struct FloatWin {
	float r[4] = { 0, 0, 0, 0 };  // x, y, w, h in 1080p units; w <= 0 until first placed
	int drag = 0;                 // 1 moving by the head, 2 sizing by the corner
	ImVec2 start;
	float r0[4] = { 0, 0, 0, 0 };
};
// The window's screen rect this frame: first placed at defSize (1080p units) centred on around, then
// kept at least minSize and inside the display.
Rect FloatWinRect(FloatWin& f, const Rect& around, ImVec2 defSize, ImVec2 minSize);
// Inside the window: the head (less headKeep px on its right, where its buttons are) moves it, the
// bottom-right corner sizes it; sets the cursor and draws the corner grip. True while dragging.
bool FloatWinHandles(FloatWin& f, const Rect& win, const Rect& head, float headKeep);

enum class ButtonKind : uint8_t {
	Plain,      // tonal control fill (secondary action)
	Primary,    // solid PrimaryAccent() Gold fill, dark ink (strictly <= 1 per viewport/panel)
	Danger,     // red text and danger border, DangerTint hover
	Quiet,      // subtle border only
	Ghost,      // nothing until hovered (icon buttons in bars)
	Toggled,    // active/selected toggle or chip (workspace tint + accent rim, not solid Primary)
	DangerFill, // opaque Ink::DangerSolid + Ink::Strong (armed destructive confirmation CTA)
};
bool Button(const char* id, const Rect& r, const char* label, ButtonKind kind = ButtonKind::Plain,
	bool enabled = true, const char* note = nullptr /* small faint text after the label, e.g. "Esc" */);
bool IconButton(const char* id, const Rect& r, Icon icon, ButtonKind kind = ButtonKind::Plain, bool enabled = true,
	const char* tooltip = nullptr);
// The width a Button needs for label (and note), padding included.
float ButtonWidth(const char* label, const char* note = nullptr);
// The caption of a button that switches between two: `a` when first, else `b`. ButtonWidth keeps room
// for the longer one, so pressing it never resizes the button or moves its neighbours. The text lives
// until the end of the frame.
const char* Either(bool first, const char* a, const char* b);

// Segmented control: one of n labels chosen. Segments share the width but never squeeze a label:
// each is at least its text plus padding (fit beats alignment). Returns true when value changed.
// tips: an optional hover tooltip per segment (nullptr entries show none).
bool Segmented(const char* id, const Rect& r, const char* const* labels, int n, int& value, bool enabled = true,
	const char* const* tips = nullptr);

// On/off switch drawn at the right end of r (vertically centred). Returns true when toggled.
bool Switch(const char* id, const Rect& r, bool& on, bool enabled = true);

// Horizontal slider on r. A drag moves the value from where it is, wherever it is pressed (Shift: five
// times finer); a click on the track sets the value there. When hasDefault is set, right-click or
// double-click on the track resets to defaultValue and a subtle default notch marks the track.
// Returns true when the value changed.
struct SliderSpec {
	float min = 0.0f, max = 1.0f;
	float step = 0.0f;        // snap (0: continuous)
	float power = 1.0f;       // >1 gives finer control near min
	bool fillFromZero = false;// fill from 0 for ranges that cross it (roll)
	bool hasDefault = false;  // renders default notch on track; right-click or dbl-click track resets
	float defaultValue = 0.0f;// clamped to [min, max] on reset
};
bool Slider(const char* id, const Rect& r, float& v, const SliderSpec& spec, bool enabled = true);
// Where the knob's centre runs on a slider drawn on r (r inset by the knob radius): place tick marks with it.
Rect SliderTravel(const Rect& r);

// The rows panels are made of: label column, control, value column.
//
// A slider row's value can be typed: double-click or Ctrl+click it. The number typed is v itself, in the
// unit valueText shows, so give v in that unit (percent as 0..100, not 0..1).
bool SliderRow(const char* id, Column& col, const char* label, float& v, const SliderSpec& spec, const char* valueText,
	bool enabled = true);
bool SwitchRow(const char* id, Column& col, const char* label, bool& on, const char* stateText = nullptr, bool enabled = true);
bool SegmentedRow(const char* id, Column& col, const char* label, const char* const* labels, int n, int& value,
	bool enabled = true);
// "−  value  +": returns -1 or +1 when a side is pressed, 0 otherwise.
int StepperRow(const char* id, Column& col, const char* label, const char* valueText, bool enabled = true);
// A dropdown: returns the chosen index when a different option is picked, -1 otherwise.
int DropdownRow(const char* id, Column& col, const char* label, const char* const* options, int n, int current,
	bool enabled = true, const char* placeholder = nullptr);
int Dropdown(const char* id, const Rect& r, const char* const* options, int n, int current,
	bool enabled = true, const char* placeholder = nullptr);
// Two or three buttons sharing a row after the label.
int ButtonsRow(const char* id, Column& col, const char* label, const char* const* labels, const ButtonKind* kinds, int n,
	const bool* enabled = nullptr);
// A muted paragraph that wraps inside the column.
void NoteRow(Column& col, const char* text, ImU32 color = Ink::Muted);

// A section header: caption, chevron, and a summary on the right when folded. Returns true when it
// was toggled; open is the caller's.
bool SectionHeader(const char* id, Column& col, const char* title, bool& open, const char* summary = nullptr,
	bool foldable = true);
// A rule across the column with a caption (Viewfinder's groups: "LENS ───────").
void GroupCaption(Column& col, const char* title);

// A two-line list row (camera keys, config cards): marker, name, meta line, trailing text, an
// optional switch. Returns true when the row was clicked (outside the switch).
struct ListRowSpec {
	const char* name = "";
	const char* meta = nullptr;
	const char* trailing = nullptr;
	bool selected = false;
	enum class Marker : uint8_t { None, Diamond, Square, Dot } marker = Marker::Diamond;
	ImU32 markerColor = 0;    // 0: Ink::Soft (Accent when selected)
	bool hasSwitch = false;
	bool* switchOn = nullptr; // toggled in place
	bool* switchChanged = nullptr;
	float thumbW = 0.0f;      // room kept at the row's left for a picture the caller draws (pixels)
	bool enabled = true;      // false suppresses click/hover highlight (prevents false affordances)
};
bool ListRow(const char* id, const Rect& r, const ListRowSpec& spec);
// The height a list row needs at this width so its name and meta lines wrap without being cut: at
// least Metric::ListRowH. Lists that stack rows give each row this height.
float ListRowHeight(const ListRowSpec& spec, float width);

// A shortcut line: key caps then the action.
void ShortcutRow(ImDrawList* dl, const Rect& r, const char* const* keys, int nKeys, const char* action);
float KeycapWidth(const char* key);
void Keycap(ImDrawList* dl, const Rect& r, const char* key);

// Top-bar workspace tabs (Studio) and command-bar pills (Viewfinder): returns the clicked index.
int TabStrip(const char* id, const Rect& r, const char* const* labels, const Workspace* workspaces, int n, int active);

// A rail item (Studio's 72 px rail, Viewfinder's dock): icon over label, accent bar when selected.
bool RailItem(const char* id, const Rect& r, Icon icon, const char* label, bool selected);

// A one-line text field with a search icon, hint and shortcut cap. Returns true when the text changed.
// focusNow focuses it (Ctrl+K).
bool SearchField(const char* id, const Rect& r, char* buf, int bufSize, const char* hint, const char* shortcut,
	bool focusNow = false);

// A hover tooltip for the last widget: 400ms cold delay, 300ms warm 0ms sibling handoff, 0ms on keyboard focus.
void Tooltip(const char* text, const char* shortcut = nullptr);

// Semantic tone for inline notices, banners and non-interactive status badges.
enum class NoticeTone : uint8_t { Info, Warn, Danger, Ok };

// Fixed-width Copy -> Copied feedback (0px layout shift; 1.6s wall-clock hold; calls ImGui::SetClipboardText).
float CopyButtonWidth(const char* label, const char* copiedLabel);
bool CopyButton(const char* id, const Rect& r, const char* label, const char* copiedLabel,
	const char* clipText, ButtonKind kind = ButtonKind::Quiet, bool enabled = true);
bool CopyIconButton(const char* id, const Rect& r, Icon icon, const char* clipText,
	const char* tooltip = nullptr, const char* copiedTooltip = nullptr,
	ButtonKind kind = ButtonKind::Ghost, bool enabled = true);

// Semantic inline notice / error / warning / ok banner. Returns true if the optional action button was clicked.
bool NoticeBanner(const char* id, Column& col, NoticeTone tone, const char* title,
	const char* detail = nullptr, const char* actionLabel = nullptr,
	ButtonKind actionKind = ButtonKind::Plain, bool actionEnabled = true);

// Canonical non-interactive Empty / Zero-Filter state with optional 1-click CTA. Returns true if clicked.
bool EmptyState(const char* id, Column& col, Icon icon, const char* title,
	const char* detail = nullptr, const char* actionLabel = nullptr,
	ButtonKind actionKind = ButtonKind::Plain);

// Non-interactive status badge / pill (distinct silhouette from buttons: prevents false affordances).
float BadgeWidth(const char* label);
void Badge(ImDrawList* dl, const Rect& r, const char* label, NoticeTone tone);

// Determinate progress bar row with tabular-nums readout. Pass fillColor = 0 for workspace accent
// (4th argument non-defaulted on ProgressRow to avoid ADL ambiguity with RenderParts::ProgressRow;
// ProgressBarRow provides the 3-arg default convenience overload).
void ProgressRow(Column& col, float fraction, const char* text, ImU32 fillColor);
void ProgressBarRow(Column& col, float fraction, const char* text, ImU32 fillColor = 0);

// Unified single-line text input with active accent focus border and Escape-to-revert.
bool TextField(const char* id, const Rect& r, char* buf, int bufSize, const char* hint = nullptr,
	bool enabled = true, ImGuiInputTextFlags extraFlags = 0, ImGuiInputTextCallback filter = nullptr);

// Inline destructive confirmation using DangerFill + Quiet Cancel and Escape disarm.
bool ConfirmedButton(Column& col, const char* id, bool& armed, const char* label,
	const char* question, const char* confirmLabel, const char* cancelLabel, bool enabled = true);

// Subtle borderless Tier-1 tonal container (depth <= 1; replaces noisy card-in-card borders).
void SurfaceBox(ImDrawList* dl, const Rect& r, float radius = -1.0f, ImU32 tint = 0);

// Wrapping option chips using ButtonKind::Toggled for the selected item (eliminates Primary CTA abuse).
int OptionChips(const char* id, Column& col, const char* label, const char* const* labels, int n,
	int selected, bool enabled = true, const bool* itemEnabled = nullptr, const char* const* tips = nullptr);

// True when the mouse is over any UI panel this frame (the host routes input with it).
bool AnyHovered();

} // namespace Ui
} // namespace Filmmaker
