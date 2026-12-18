#pragma once

// What the timeline's files share (UiTimeline.cpp, UiTimelineLanes.cpp, UiTimelineGraph.cpp): the
// visible window, the rows, the selection of camera keys, the actions every surface of the timeline
// sends, the gesture in progress, the small controls the transport is built from and the menus.
//
// The commands are the ones the old Panorama timeline sent: the TIMELINE dock (GraphEditorJs.h:
// `grapheditor ...`, the playhead, the render range, snap, cache, view), the camera timeline
// (CameraTimelineCommand.cpp: `camtl ...`), the path shake menu (CamPathShakeCommand.cpp:
// `pathshake ...`) and the demo bar (`skip`, `timescale`).
//
// Engine-free.

#include "UiTimeline.h"

#include <imgui.h>

#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Tl {

// Colours with a fixed meaning on every timeline: the playhead, camera cuts, the playback loop and
// the render range (the old dock's renderAccent).
constexpr ImU32 kPlayheadRed = Rgb(0xff5a5a);
constexpr ImU32 kCutTeal = Rgb(0x59d1b5);
constexpr ImU32 kLoopGreen = Rgb(0x7be08e);
constexpr ImU32 kRangeGrey = Rgb(0xaeb4bc);
// The graph's channel colours and names, in channel order (x y z pitch yaw roll fov).
extern const ImU32 kChannelColor[TimelineModel::kChannels];
extern const char* const kChannelName[TimelineModel::kChannels]; // English, T() at draw

// ------------------------------------------------------------------------------------------- view

// The visible tick window mapped onto [x0, x1].
struct View {
	double t0 = 0.0, t1 = 1.0;
	float x0 = 0.0f, x1 = 1.0f;
	double Span() const { return t1 > t0 ? t1 - t0 : 1.0; }
	float X(double t) const { return x0 + (float)((t - t0) / Span()) * (x1 - x0); }
	double T(float x) const { return t0 + (double)((x - x0) / (x1 > x0 ? x1 - x0 : 1.0f)) * Span(); }
	bool Visible(double t, float marginPx = 0.0f) const { const float x = X(t); return x >= x0 - marginPx && x <= x1 + marginPx; }
};

// The whole navigable range: the demo, or a window around what is known when it has no bounds yet.
void Domain(const PanelCtx& c, double& d0, double& d1);
// The saved window (PanelCtx::Value "tl.t0" / "tl.t1"), first framed on the current round.
View LoadView(PanelCtx& c, float x0, float x1);
void StoreView(PanelCtx& c, const View& v);
// Zoom about an anchor tick, pan, clamp to the domain. They change the window only; StoreView saves it.
void ZoomAt(const PanelCtx& c, View& v, double anchor, double factor);
void PanBy(const PanelCtx& c, View& v, double dt);
void Frame(const PanelCtx& c, View& v, double a, double b); // fit [a, b] with a margin
void Clamp(const PanelCtx& c, View& v);

// ------------------------------------------------------------------------------------------- rows

enum : int { kRowKills = 0, kRowPath, kRowPos, kRowRot, kRowFov, kRowShake, kRowScene, kRowFixed };

struct Rows {
	float top = 0.0f;        // y of row 0, scrolled
	float h = 28.0f;         // row height, client px
	float clipY0 = 0.0f, clipY1 = 0.0f;
	int count = kRowFixed;   // fixed rows, then one per armed scene property
	const std::vector<int>* sceneProps = nullptr; // indices into SceneKeysModel::props
	float Y(int i) const { return top + h * (float)i; }
	int At(float y) const {
		if (y < clipY0 || y >= clipY1 || y < top) return -1;
		const int i = (int)((y - top) / h);
		return (i >= 0 && i < count) ? i : -1;
	}
	int SceneProp(int row) const {
		const int i = row - kRowFixed;
		return (sceneProps && i >= 0 && i < (int)sceneProps->size()) ? (*sceneProps)[(size_t)i] : -1;
	}
};
// The camera channels a row shows: count, written to out (up to 7).
int RowChannels(int row, int* out);
// The row the Graph view shows (the last camera row clicked; PanelCtx::Value "tl.graphRow").
int GraphRow(PanelCtx& c);
void SetGraphRow(PanelCtx& c, int row);

// ------------------------------------------------------------------------------------------- shared

ImDrawList* DL();
// An invisible hit target over r: ItemAdd + ButtonBehavior (left, right and middle buttons). True on
// the press; *iid receives its id (a gesture's owner).
bool Hit(const char* id, const Rect& r, bool* hovered, bool* held, ImGuiID* iid);
// The button of this frame's press (0 left, 1 right, 2 middle).
int PressedButton();
// The tick the playhead is drawn at: a drag in progress here, the shared cursor, or the demo.
double PlayheadTick(const PanelCtx& c);
// m:ss.hh (or m:ss) of a tick, from the demo's first tick; into the text ring.
const char* TimeText(const DemoModel& d, double tick, bool hundredths);
// A signed number with the typographic minus ("−214"), into the ring.
const char* Num(double v, int decimals, const char* unit = "");

// The time snap (settings ui editor.graph.snap): the step in ticks for this window, 0 off. Alt
// places freely.
double SnapStep(const TimelineModel& tl, const View& v);
double SnapTick(const TimelineModel& tl, const View& v, double t);

// The camera keys selected on the timeline: the path's selected key plus the keys added with Shift,
// Ctrl+A or a box. Kept by tick, so a retime or an insertion never moves it to another key.
void SyncSelection(const CameraPathModel& p);
bool KeySelected(const CameraPathModel& p, int index);
int SelectedKeyCount(const CameraPathModel& p);
void SelectedKeys(const CameraPathModel& p, std::vector<int>& out); // indices, ascending
void SelectKey(PanelCtx& c, int index, bool add);                    // camtl select, unless added
void SelectKeys(PanelCtx& c, const std::vector<int>& indices, bool add);
void ClearKeySelection();
int KeyAtTick(const CameraPathModel& p, int tick); // index, -1 none

// The graph model owns the selection and the edits while Graph shows its live curves.
bool GraphDomain(const PanelCtx& c);
int GraphSelCount(const PanelCtx& c);

// Actions: the same lines the old timeline queued for each.
void Scrub(PanelCtx& c, double tick);               // grapheditor playhead (the world follows)
void SeekTo(PanelCtx& c, double tick);              // the dock's release, or camtl playfrom while the path plays
void TogglePlay(PanelCtx& c);
void JumpKey(PanelCtx& c, int dir);                 // |◀ ▶|: the previous / next key
void EaseSelection(PanelCtx& c, const char* mode);  // in | out | inout
void InterpSelection(PanelCtx& c, bool smooth);
void DeleteSelection(PanelCtx& c);
void UndoRedo(PanelCtx& c, bool redo);
void SelectAll(PanelCtx& c);
void ClearSelection(PanelCtx& c);
// Moves the selected camera keys by dt ticks, in an order that never lands one key on another's
// tick. Clamp first: ClampKeyShift keeps every key short of its unselected neighbours.
void MoveSelectedKeys(PanelCtx& c, int dt);
int ClampKeyShift(const CameraPathModel& p, int firstTick, int dt);
void Fit(PanelCtx& c, View& v);

// ------------------------------------------------------------------------------------------- gesture

// One pointer gesture at a time, across the ruler, the lanes, the graph and the strips.
struct Gesture {
	enum Type : uint8_t { None, Scrub, Pan, Box, Keys, GraphKeys, Handle, RangeIn, RangeOut, RangeMove, StripPan };
	Type type = None;
	ImGuiID owner = 0;         // the hit target that started it (its release ends it)
	ImVec2 start;              // press position
	bool moved = false;        // left the click radius
	double t0 = 0.0, t1 = 0.0; // the window at the press
	double tick = 0.0;         // Scrub: the dragged tick; Keys/GraphKeys: the lead key's tick at the press
	double lastTick = -1.0;    // Scrub: the last tick sent
	int dt = 0;                // Keys: the clamped shift shown while dragging
	double gdt = 0.0, gdv = 0.0;   // GraphKeys: the delta sent so far (graph model) / shown (camera keys)
	int ch = -1, id = -1, side = 0; // GraphKeys (camera keys) and Handle: the key and side
	int key = -1;              // the key pressed (index or graph id)
	int r0 = 0, r1 = 0;        // RangeIn/Out/Move: the range being dragged
	bool narrow = false;       // a press on an already selected key narrows to it on a plain click
	bool add = false;          // Shift
	bool slim = false;         // started in the slim strip
};
Gesture& G();
// Starts a gesture owned by iid at the pointer.
Gesture& Begin(Gesture::Type type, ImGuiID iid);
// True once the pointer has left the click radius of the gesture's press (latches g.moved).
bool Moved(Gesture& g);
// True while the gesture owned by iid runs; Released() on the frame its button came up.
bool Owns(ImGuiID iid);
bool Released(ImGuiID iid, bool held);
void End();

// ------------------------------------------------------------------------------------------- lanes

// The ruler: time labels, the render range, the loop, cues, cuts and the playhead's head. Press and
// drag scrubs; the render range's edges and body drag.
void Ruler(PanelCtx& c, const Rect& r, View& v);
// The keyframe lanes (Keyframes view) under the ruler.
void Lanes(PanelCtx& c, const Rect& r, View& v, const Rows& rows);
// The graph (Graph view) in the lanes' place.
void Graph(PanelCtx& c, const Rect& r, View& v, int row);
// The graph's channel legend, drawn after the playhead so the line passes under the chips.
void GraphLegend(PanelCtx& c, const Rect& r, int row);
// A demo event's mark at `at` (radius r), read from the watched player's side: their kills are filled
// green, their deaths are a red cross, everyone else's kills are a grey ring. A headshot gets a centre
// dot. Bombs are amber squares. Round ends draw nothing here (the lanes rule them).
void EventMark(ImDrawList* dl, const DemoModel& d, const DemoModel::Event& e, ImVec2 at, float r);
// A demo event's tooltip in the active language ("poo → Ryder (AK-47, headshot)", "Bomb planted"), into
// the text ring; nullptr for a round end.
const char* EventText(const DemoModel::Event& e);
// The event nearest x within `reach` pixels that has a tooltip, or nullptr.
const DemoModel::Event* EventNear(const DemoModel& d, const View& v, float x, float reach);
// Kill and death marks: the watched player's are big, everyone else's small, all times the size the
// Kills row's name sets (kKillMarkKey, saved with the shell).
constexpr char kKillMarkKey[] = "tl.killMarks";
float KillMarkScale(PanelCtx& c);
float KillMarkRadius(PanelCtx& c, const DemoModel& d, const DemoModel::Event& e);
// The red playhead over [top, bottom].
void Playhead(const PanelCtx& c, const View& v, float top, float bottom, bool head);
// Wheel over a time area: zoom around the pointer (Shift: pan). True when it changed the window.
bool WheelZoom(PanelCtx& c, View& v, const Rect& r);
// The selection box of a Box gesture, drawn over r.
void DrawBox(const Rect& r);

// ------------------------------------------------------------------------------------------- controls

// A quiet button that stays lit while on.
bool ToggleButton(const char* id, const Rect& r, const char* label, bool on, const char* tooltip = nullptr);
// "◀ label ▶": returns -1 or +1 for the arrows, 2 when the label was clicked (open its list).
int StepPicker(const char* id, const Rect& r, const char* label, bool enabled = true);
float StepPickerWidth(const char* label);
// "label ▾": true when clicked (open its list).
bool MenuButton(const char* id, const Rect& r, const char* label, bool enabled = true);
float MenuButtonWidth(const char* label);
// The playback speed dial (UiTimelineDial.cpp): a ribbed drum on a log 0.05x..20x track that turns
// while the demo plays, as fast as it plays. Drag scrubs, a click jumps to the zone under it, the
// wheel steps through presets.
void SpeedDial(PanelCtx& c, const Rect& r);
float SpeedDialMinWidth(); // the narrowest its zone labels fit in

// ------------------------------------------------------------------------------------------- menus

struct MenuItem {
	enum Kind : uint8_t { Item, Head, Sep, Caption };
	Kind kind = Item;
	const char* label = "";
	const char* hint = nullptr;   // faint text at the right (a shortcut, a value); Head: the title line
	bool check = false;
	bool enabled = true;
	bool danger = false;
	bool sub = false;             // opens a submenu on hover (the caller draws it)
	bool keep = false;            // a click leaves the menu open
	ImU32 color = 0;              // optional text colour override (0 = default)
	int id = 0;
};
void OpenMenuAt(ImGuiID id, ImVec2 at);
// Draws the popup id with items. *clicked receives the id of the item clicked (-1 none);
// *hoveredSub the id of a hovered sub item and *subRow its row. When it returns true the popup is
// begun: draw any submenu, then call EndMenu.
bool BeginMenu(ImGuiID id, const MenuItem* items, int n, float w, int* clicked, int* hoveredSub = nullptr,
	Rect* subRow = nullptr);
void EndMenu();
// A list popup (rounds, players, views, speeds, snap): the picked index, -1 none.
int ListMenu(ImGuiID id, const char* const* labels, int n, int current, float w, const char* title = nullptr);

// The camera key menu (right-click a key) and the shake menu (right-click the Camera shake row).
// Opened by a lane, drawn once a frame by Timeline().
void OpenKeyMenu(int keyIndex, ImVec2 at);
void OpenShakeMenu(int tick, ImVec2 at);
void KeyMenus(PanelCtx& c);

} // namespace Tl
} // namespace Ui
} // namespace Filmmaker
