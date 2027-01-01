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

#include <string>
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

enum : int { kRowKills = 0, kRowPath, kRowPos, kRowRot, kRowFov, kRowShake, kRowStrength, kRowSpeed, kRowScene, kRowFixed };

// A row under "Scene keys": a card of settings ("Fog"), an animated property in it, a placed camera or
// light, or one of that object's parts (Position is X, Y and Z in one row). Cards and objects fold.
struct SceneRow {
	enum Kind : uint8_t { Property, Object, Part, Group };
	Kind kind = Property;
	int first = 0, count = 1; // its properties, in SceneKeysModel::props (a card's are listed in its group)
	int object = -1;          // index into SceneKeysModel::objects
	int group = -1;           // index into SceneKeysModel::groups
	bool Folds() const { return kind == Object || kind == Group; }
};

struct Rows {
	float top = 0.0f;        // y of row 0, scrolled
	float h = 28.0f;         // row height, client px
	float clipY0 = 0.0f, clipY1 = 0.0f;
	int count = kRowFixed;   // fixed rows, then the scene rows
	bool folded[kRowFixed] = {}; // fixed rows inside a folded layer, or hidden: not drawn
	const std::vector<SceneRow>* scene = nullptr;
	bool Shown(int i) const { return i >= kRowFixed || !folded[i]; }
	float Y(int i) const { // of a row not drawn: where it would open
		int n = i;
		for (int k = 0; k < kRowFixed && k < i; ++k) n -= folded[k] ? 1 : 0;
		return top + h * (float)n;
	}
	int Slots() const { // rows drawn
		int n = count;
		for (bool f : folded) n -= f ? 1 : 0;
		return n;
	}
	int At(float y) const {
		if (y < clipY0 || y >= clipY1 || y < top) return -1;
		int slot = (int)((y - top) / h);
		for (int i = 0; i < count; ++i)
			if (Shown(i) && slot-- == 0) return i;
		return -1;
	}
	const SceneRow* Scene(int row) const {
		const int i = row - kRowFixed;
		return (scene && i >= 0 && i < (int)scene->size()) ? &(*scene)[(size_t)i] : nullptr;
	}
};
// The saved fold of a layer, a card or an object: true while open. nullptr for a row that has none.
bool* FoldOf(PanelCtx& c, int row);
bool* FoldOf(PanelCtx& c, const SceneRow& sr);
// Rows can be hidden one by one (right-click > Hide) or all but the keyed ones (U). The button in the
// column's header lists what is hidden and brings it back.
bool FixedHidden(const PanelCtx& c, int row);
void HideRow(PanelCtx& c, int row, const SceneRow* sr);
void RowsButton(PanelCtx& c, const Rect& r);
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
// Where a dragged key (or, with Shift, the playhead) lands: on the playhead, another key, a cue, a loop
// or render end or one of the watched player's marks when one is near, else on the step. It works while
// Snap is on or Shift is held. MagnetX is the line to draw where it caught, negative without one.
double MagnetTick(const PanelCtx& c, const View& v, double t, bool playhead);
double& MagnetLine();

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
bool AddKeyHeld();                                 // Shift or Ctrl: a click adds to the selection

// ---- the scene rows (UiTimelineScene.cpp). The scene track owns its selection
// (SceneKeysModel::Key::sel) and every edit is a `scenekeys ...` line.
struct SceneKeyRef { int ch = -1, id = 0, tick = 0; };
// The rows under "Scene keys": the animated properties, then every placed camera and light.
void BuildSceneRows(PanelCtx& c, std::vector<SceneRow>& out);
const SceneKeysModel::Property* SceneProperty(const SceneKeysModel& m, int channel);
// Drawn and edited in the tracks column: the name, the value at the playhead (drag, double-click, a
// colour, a list), previous / add / next key, and the eye that turns the keys off.
void SceneRowColumn(PanelCtx& c, const Rect& row, const SceneRow& sr);
void ShakeRowColumn(PanelCtx& c, const Rect& row, bool speed);
// Position, Rotation and Field of view of the camera path: the key under the playhead's values (a drag
// between keys places a key there first), or what the camera shows. Returns the x left of them.
float CameraRowColumn(PanelCtx& c, const Rect& row, int which);
// Previous / add or remove / next at the right end of a row; returns the x left of it.
float CameraNav(PanelCtx& c, const Rect& row);
// The running shake's name with its list, and previous / add or remove / next; the x left of them.
float ShakeNav(PanelCtx& c, const Rect& row);
// A row's name in the id stack and in the hide flags: it survives another row coming or going.
std::string RowId(const SceneKeysModel& m, const SceneRow& sr);
// The properties of a row, as indices (nullptr: every animated property).
void RowProps(const SceneKeysModel& m, const SceneRow* row, std::vector<int>& out);
// The keys of a row (the summary row: every property's), all of them or those on one tick.
void RowKeys(const SceneKeysModel& m, const SceneRow* row, int tick, bool all, std::vector<SceneKeyRef>& out);
// How many scene keys are selected; 0 in the slim strip, which has no scene rows.
int SceneSelCount(const PanelCtx& c);
enum class SelMode : uint8_t { Replace, Add, Remove };
void SelectSceneKeys(PanelCtx& c, const std::vector<SceneKeyRef>& keys, SelMode how);
void ClearSceneSelection(PanelCtx& c);
// Keeps every selected key short of its unselected neighbours, as ClampKeyShift does for the path.
int ClampSceneShift(const SceneKeysModel& m, int firstTick, int dt);
void MoveSceneSelection(PanelCtx& c, int dt);
// The shake keys selected on the Strength and Speed rows, by tick.
bool ShakeSelected(int tick);
int ShakeSelCount();
void SelectShake(int tick, bool add);
void ClearShakeSelection();
void DeleteShakeSelection(PanelCtx& c);
void SetShake(PanelCtx& c, const TimelineModel::Shake& s, bool speed, int value);
// A step of the running ShakeValue gesture; its release or Esc closes the undo step it opened.
void DragShake(PanelCtx& c, const TimelineModel::Shake& s, int value);
// Right-click menus: a scene key or a scene row at a tick; empty timeline at a tick; "+ Track".
void OpenSceneMenu(const SceneKeysModel& m, const SceneRow* row, int tick, bool onKey, ImVec2 at);
void OpenEmptyMenu(int tick, ImVec2 at);
void OpenRowMenu(int row, int tick, ImVec2 at); // a fixed row's name
void OpenCueMenu(int tick, ImVec2 at);          // a cue on the ruler: go to it, rename it, remove it
void AddCue(PanelCtx& c, int tick);             // or opens the name of the one already there
// Goes to a tick and places a camera key there with the view you have, then does what comes next.
enum class Then : uint8_t { Nothing, AddShake, ShakeMenu };
void PlaceCameraKey(PanelCtx& c, int tick, Then then, ImVec2 at);
// Adds a shake to the camera key at a tick: the one running there, else the first of the list.
void AddShakeKey(PanelCtx& c, int tick);
// Ctrl+C / Ctrl+V: the selected camera keys and scene keys together.
void CopySelection(PanelCtx& c);
void PasteAt(PanelCtx& c, int tick);
bool CanPaste(const PanelCtx& c);
void SelectFrom(PanelCtx& c, int tick);         // every key from a tick on: a drag then makes room
// Keys a scene row at a tick with the values it has there.
void AddSceneKeys(PanelCtx& c, const SceneRow& row, int tick);
void OpenTrackMenu(ImVec2 at);
void SceneMenus(PanelCtx& c, View* v);
void RowMenus(PanelCtx& c, View* v); // UiTimelineRows.cpp: the layer, empty timeline, cue and Tracks menus
void ShowOnGraph(PanelCtx& c, int row, const SceneRow* sr);
void SelectRow(PanelCtx& c, int row);              // every key of a fixed row, alone
void SetRange(PanelCtx& c, bool in, int tick);     // the render range's In or Out
// A one-line field in a small popup. True on Enter, with the text in typed; frames starts at 0.
bool FieldPopup(ImGuiID id, ImVec2 at, const char* caption, const char* value, bool numeric, int& frames, std::string& typed);
// A plain-key shortcut (U, M, I, O, \, Up, Down) stands down where the user has put a director key.
bool PlainKeyFree(const PanelCtx& c, ImGuiKey key);
// True while the timeline is drawn as the slim strip.
bool& SlimMode();

// The graph model owns the selection and the edits while Graph shows its live curves.
bool GraphDomain(const PanelCtx& c);
int GraphSelCount(const PanelCtx& c);

// Actions: the same lines the old timeline queued for each.
void Scrub(PanelCtx& c, double tick);               // grapheditor playhead (the world follows)
void SeekTo(PanelCtx& c, double tick);              // the dock's release, or camtl playfrom while the path plays
void TogglePlay(PanelCtx& c);
void JumpKey(PanelCtx& c, int dir, bool marks = false); // |◀ ▶|: the previous / next key; marks: cues and cuts too
void JumpKill(PanelCtx& c, int dir);                    // previous / next watched-player kill (fallback: any kill)
// Cross-column row hover sync (latched once per frame in Docked(), -1 none).
int& HoveredRow();
// Pending async PlaceCameraKey target tick (-1 none; stamped by UiTimelineRows.cpp, read by Lanes/Graph).
void SetPendingPlaceTick(int tick);
int PendingPlaceTick();
void EaseSelection(PanelCtx& c, const char* mode);  // in | out | inout
void InterpSelection(PanelCtx& c, bool smooth);
void DeleteSelection(PanelCtx& c);
void UndoRedo(PanelCtx& c, bool redo);
void SelectAll(PanelCtx& c);                        // every key, camera and scene
void SelectAllCamera(PanelCtx& c);
void ClearSelection(PanelCtx& c);
// Moves the selected camera keys by dt ticks, in an order that never lands one key on another's
// tick. Clamp first: ClampKeyShift keeps every key short of its unselected neighbours.
void MoveSelectedKeys(PanelCtx& c, int dt, bool inEdit = false); // inEdit: the caller holds the edit open
int ClampKeyShift(const CameraPathModel& p, int firstTick, int dt);
void Nudge(PanelCtx& c, int dt);                    // Alt+arrows: the selected keys, camera and scene
// Stretching the spacing of the selected keys about a pivot (Alt-drag its first or last key).
int StretchedTick(int tick, double pivot, double factor);
bool SelectionEnds(const PanelCtx& c, int& a, int& b); // first and last selected tick; false with fewer than two
bool CanStretch(const PanelCtx& c, double pivot, double factor);
void StretchSelection(PanelCtx& c, double pivot, double factor);
void SelectTicks(const std::vector<int>& ticks);    // camera keys that are about to exist (a paste)
void Fit(PanelCtx& c, View& v);

// ------------------------------------------------------------------------------------------- gesture

// One pointer gesture at a time, across the ruler, the lanes, the graph and the strips.
struct Gesture {
	enum Type : uint8_t { None, Scrub, Pan, Box, Keys, GraphKeys, Handle, RangeIn, RangeOut, RangeMove, StripPan,
		LoopIn, LoopOut, ShakeValue, SceneGraphKeys, SceneHandle, Stretch };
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
	bool scene = false;        // Keys: the pressed key is a scene key
	double pivot = 0.0, factor = 1.0; // Stretch: the end that stays, and how far the rest has come
};
// Esc: drops the drag in progress and puts back what it changed. True when there was one.
bool CancelGesture(PanelCtx& c);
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
// The scene keys of the curves the graph shows.
void GraphSceneKeys(PanelCtx& c, std::vector<SceneKeyRef>& out);
// The graph's channel legend,drawn after the playhead so the line passes under the chips.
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
// Wall-clock DeltaTime-normalized edge scroll while a drag extends past [v.x0, v.x1]
// (implemented in UiTimeline.cpp; named EdgeScrollView to stay unambiguous with Wave-2A UiTimelineLanes.cpp).
bool EdgeScrollView(const PanelCtx& c, View& v, float mx);
// Major ruler step in seconds for the current window (implemented in UiTimelineLanes.cpp in Wave 2B).
double RulerStep(const DemoModel& d, const View& v);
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
MenuItem Row(const char* label, int id, const char* hint = nullptr, bool enabled = true);
MenuItem Line();
MenuItem Title(const char* label);
float MenuWidth(const std::vector<MenuItem>& items, float least); // wide enough for every label and hint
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
