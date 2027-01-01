#pragma once

// Config › Look's scene cards (LookScene.h): what their files share. LookScene.cpp holds the card
// entry points, ROUND HEAT MAP and the MAP card; LookSceneObjects.cpp the SCENE OBJECTS outliner, the
// selected object's card (light, mesh, CS2 asset, effect, group, selection, rig) and the menus;
// LookSceneLibrary.cpp the LIBRARY, DECALS & MEDIA and MAP LIGHTS pages; LookSceneOverlay.cpp what
// draws and takes the pointer over the game picture (the gizmos, markers, hover, paint brush, decal
// drags and the map view).
//
// Ported from Panorama/ConfigHudOutlinerJs.h, ConfigHudPropsJs.h, ConfigHudDecalsJs.h,
// ConfigHudRigJs.h, ConfigHudEnvironmentTabJs.h (the object inspectors), ConfigHudEnvironmentGizmoJs.h,
// ConfigHudPropsGizmoJs.h, ConfigHudHeatmapJs.h and ConfigHudAltEnvironmentJs.h. Every console line is
// the one those scripts sent.
//
// Engine-free.

#include "ConfigCameraUi.h"
#include "LookScene.h"

#include "../Model/SceneObjectsModel.h"
#include "../UiTimelineInternal.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace LookSc {

using SO = SceneObjectsModel;

// --------------------------------------------------------------------------------------- colours
// Colours that name a kind of object, as the Panorama outliner drew them (candidates for UiTheme).
constexpr ImU32 kKindAsset = Rgb(0x80bdff);   // a CS2 asset
constexpr ImU32 kKindLight = Rgb(0xf2d394);   // a light
constexpr ImU32 kKindMesh = Rgb(0xb9a3ff);    // your mesh
constexpr ImU32 kKindCamera = Rgb(0xffd76a);  // a camera object
constexpr ImU32 kKindGroup = Rgb(0xe0b861);   // a group, and the selection chip
constexpr ImU32 kKindEffect = Rgb(0xffb86b);  // a placed particle effect
constexpr ImU32 kRenderOff = Rgb(0xe05a5a);   // the camera column while left out of renders
// The gizmos (the axis it moves along or turns about) and the in-view outlines.
constexpr ImU32 kAxisX = Rgb(0xff6767);
constexpr ImU32 kAxisY = Rgb(0x6be699);
constexpr ImU32 kAxisZ = Rgb(0x65aaff);
constexpr ImU32 kBoundsBox = Rgb(0xf2d394, 0x88);   // the selected prop's box
constexpr ImU32 kBoundsEnv = Rgb(0xf2d394, 0xbb);   // a light's or mesh's box while it is moved
constexpr ImU32 kPlaceBox = Rgb(0x7fe0d0, 0xcc);    // the box of a model being placed
constexpr ImU32 kBrushPaint = Rgb(0x7fe0d0, 0xdd);  // the paint brush circle
constexpr ImU32 kBrushErase = Rgb(0xff6767, 0xdd);  // the brush while it erases
// The map view's demo layer: the players now, and where the walked paths land.
constexpr ImU32 kLandOn = Rgb(0x4ade80);
constexpr ImU32 kLandFloating = Rgb(0xfacc15);
constexpr ImU32 kLandUnder = Rgb(0xa855f7);
constexpr ImU32 kLandOutside = Rgb(0xf85252);

inline ImU32 RgbOf(uint32_t rgb, uint32_t a = 255) { return Rgb(rgb, a); }

// ------------------------------------------------------------------------------------- commands
void Props(PanelCtx& c, const char* fmt, ...) IM_FMTARGS(2);   // mirv_filmmaker props ...
void Env(PanelCtx& c, const char* fmt, ...) IM_FMTARGS(2);     // mirv_filmmaker environment ...
void Rig(PanelCtx& c, const char* fmt, ...) IM_FMTARGS(2);     // mirv_filmmaker rig ...
void Decal(PanelCtx& c, const char* fmt, ...) IM_FMTARGS(2);   // mirv_filmmaker decals ...
void Alt(PanelCtx& c, const char* fmt, ...) IM_FMTARGS(2);     // mirv_filmmaker altenv ...

// A file name ends in .vpcf: a particle effect, not a model.
bool IsEffect(const std::string& model);

// ------------------------------------------------------------------------------------- the outliner

// One outliner item, from either backend: a CS2 asset (key p<id>) or an Environment light, mesh or
// camera (key e<id>).
struct Item {
	std::string key;
	bool prop = false;       // a CS2 asset (Props), else an Environment object
	int id = 0;
	std::string name, kind;  // asset, light, mesh, camera
	std::string group;
	bool visible = true, render = true, locked = false;
};
std::vector<Item> Items(const SO& m);
const Item* FindItem(const std::vector<Item>& items, const std::string& key);
// "point light 3", "Camera 2", or the mesh's file
std::string ObjectName(const SO::EnvObject& o);

// UI-only state of the scene cards (this session; not saved).
struct State {
	// Outliner
	int page = 0;                         // 0 Outliner, 1 Library, 2 Decals & Media, 3 Map lights
	std::string sel;                      // the current item's key, "g:<name>" for a group, "" none
	std::set<std::string> multi;          // the rest of a multi-selection
	std::string anchor;                   // the last clicked row (Shift-click ranges from it)
	std::vector<std::string> order;       // item rows in drawn order, for Shift ranges
	std::map<std::string, bool> open;     // groups folded open
	int filter = 0;                       // 0 all, 1 CS2 assets, 2 lights, 3 your meshes, 4 cameras
	char outlinerQuery[48] = {};          // live outliner name/group filter (transient)
	std::string isolate;                  // the isolated group
	bool memoValid = false;
	std::map<std::string, bool> memo;     // what was shown before Isolate
	int lastProp = 0, lastEnv = 0;        // the backends' selections last seen
	std::string clip;                     // Ctrl+C
	std::string groupName;                // the selected group's name, as typed into its field
	std::string texChannel = "albedo";    // a mesh's texture slot
	bool colourOpen = false;              // the colour bar's channels shown
	// Rig
	std::string pendingKind;              // an Attach to kind picked before its Which
	int pendingFor = 0;
	// Library
	bool mine = false;                    // the Meshes view (the meshes folder, not the catalog)
	std::string meshPick;
	std::string previewModel, previewName, previewFolder;
	std::vector<std::string> brushSet;    // Ctrl-picked models for the brush
	std::string brushSig;
	bool requested = false;
	char query[48] = {};
	std::string querySeen;
	float resultsScroll = 0.0f;
	bool resetLibraryScroll = false;
	// Transient safety arming (never persisted)
	bool mapLightsResetArmed = false;
	double mapLightsResetAt = -100.0;
	// Menus
	std::vector<Tl::MenuItem> menu;
	std::vector<std::string> menuText;    // labels the menu points into
	std::vector<std::function<void(PanelCtx&)>> menuActs;
	// The confirm before a removal of more than one object (or before a rig's keys go)
	std::string confirmTitle, confirmText, confirmOk;
	std::function<void(PanelCtx&)> confirmAct;
	// Seen this frame
	int objectsFrame = -10, mapFrame = -10;

	// In the view (LookSceneOverlay.cpp): what the pointer started and has not finished.
	bool grabbing = false;                // a prop grab (pickgrab / grab) awaiting its release
	int grabAxis = -1;                    // 0..2 when dragging a single axis handle, -1 otherwise
	bool paintDown = false;               // a paint stroke awaiting `paint release`
	bool hoverSent = false;               // `hoverat` asked; `hoverat -1 -1` clears it
	bool envDragLocal = false, envDragAck = false;
	int envDragRevision = 0;
	bool decalGrabbing = false;
	float lastU = -1.0f, lastV = -1.0f, decalU = -1.0f, decalV = -1.0f;
	bool lastSnap = false;
	bool menuPending = false;             // a right-click's pick, waiting for its result
	int menuWas = 0, menuWasEnv = 0;
	double menuAt = 0.0;
	ImVec2 menuPos;

	// MAP: the alignment being edited leads C++'s echo while it is dragged (here or in the view).
	float altDraft[4] = { 0, 0, 0, 0 };   // x, y, z, yaw
	bool altDragging = false;
	double altLastSend = -10.0;
	int altSyncFrame = -10;
	// The map view
	int mvKind = 0;                       // 0 all, 1 workshop, 2 installed
	int mvPage = 0;
	char mvQuery[48] = {};
	std::string mvQuerySeen;
	float mvZoom = 1.0f, mvPanX = 0.0f, mvPanY = 0.0f;
	std::string mvKey;                    // what the fit was made for (pictures and canvas size)
	int mvDrag = 0;                       // 0 none, 1 move, 2 turn, 3 pan
	ImVec2 mvStart;
	float mvBase[4] = { 0, 0, 0, 0 };
	float mvPivot[2] = { 0, 0 };
	ImVec2 mvPivotScreen;
	float mvA0 = 0.0f, mvPan0[2] = { 0, 0 };
	// Viewfinder's map view window: its place and size, moved by its head and sized by its corner.
	FloatWin mvWin;
	bool mvWinFront = false;              // bring it in front once, when it opens
	float mvAlignH = 0.0f;                // the window's alignment rows, measured last frame (px)
};
State& St();

// The selection's items (multi plus the current one).
std::vector<Item> Picked(const std::vector<Item>& items);
bool IsPicked(const std::string& key);
void Select(PanelCtx& c, const Item& it);
void SetFlag(PanelCtx& c, const Item& it, const char* field, bool on); // visible, render, locked
void SetGroup(PanelCtx& c, const Item& it, const std::string& name);
std::string NewGroupName(const std::vector<Item>& items);
void RemoveAll(PanelCtx& c, const std::vector<Item>& items);
// Removes at once when one; asks first when more.
void ConfirmRemove(PanelCtx& c, const std::vector<Item>& items, const std::string& title);
// Asks title / text with an ok button that runs act.
void Confirm(const std::string& title, const std::string& text, const std::string& ok, std::function<void(PanelCtx&)> act);
void StartIsolate(PanelCtx& c, const std::vector<Item>& items, const std::string& group);
void EndIsolate(PanelCtx& c, const std::vector<Item>& items);
// An item's row menu (right-click a row, or an object in the view); several picked: the bulk menu.
void OpenItemMenu(PanelCtx& c, const std::vector<Item>& items, const Item& it, ImVec2 at);
void OpenGroupMenu(PanelCtx& c, const std::vector<Item>& items, const std::string& group, ImVec2 at);
// The + Add menu.
void OpenAddMenu(PanelCtx& c, ImVec2 at);
// Draws the open menu and the confirm, once a frame (from the overlay).
void DrawPopups(PanelCtx& c);
// Delete, Ctrl+D, Ctrl+C, Ctrl+V on the outliner's selection.
void Keys(PanelCtx& c);
// Mirrors the backends' selection into the outliner (a pick in the view moves it too).
void SyncSelection(const SO& m, const std::vector<Item>& items);

// ------------------------------------------------------------------------------------- pages

void ObjectsInspector(PanelCtx& c, Column& col);
void OutlinerPage(PanelCtx& c, Column& col);
void LibraryPage(PanelCtx& c, Column& col);
void DecalsPage(PanelCtx& c, Column& col);
void MapLightsPage(PanelCtx& c, Column& col);
void ShowModel(PanelCtx& c, const std::string& model, const std::string& name, const std::string& folder);

void HeatMapInspector(PanelCtx& c, Column& col);
void MapInspector(PanelCtx& c, Column& col);
// The alignment rows (Move east / north / up, Turn, Auto align, the 90-degree turns): the Map card's
// "Line them up" group and Viewfinder's map view window draw the same ones.
void AlignRows(PanelCtx& c, Column& col, bool compact);

// The overlay parts (LookSceneOverlay.cpp).
void ObjectsOverlay(PanelCtx& c, const Rect& game, bool interactive);
void MapViewOverlay(PanelCtx& c, const Rect& game);
bool MapViewShown(PanelCtx& c);
// Esc in the view: true when it ended something (move arrows, a placement, a paint, a drag, the map view).
bool ViewEscape(PanelCtx& c);
// Config › Look stops showing: lets go of the pointer and ends a placement or a paint.
void ViewLeave(PanelCtx& c);
// The decals page takes the view's drags while it shows.
bool DecalsViewActive(PanelCtx& c);
// MAP's alignment: takes C++'s draft unless a drag leads (once a frame), and sends the draft.
void SyncAltDraft(PanelCtx& c);
void SendAltDraft(PanelCtx& c);

// ------------------------------------------------------------------------------------- rows

// A small heading inside a group.
void SubHead(Column& col, const char* text);
// A muted wrapped line.
void Note(Column& col, const char* text, ImU32 color = Ink::Muted);
// Equal buttons across the row; returns the pressed index or -1. kinds and enabled may be null.
int ButtonRow(Column& col, const char* id, const char* const* labels, int n, const ButtonKind* kinds = nullptr,
	const bool* enabled = nullptr, const char* const* tips = nullptr);
// A slider row with a range, decimals and unit; queues `fmt` with the value when it moves.
bool Slider(PanelCtx& c, Column& col, const char* id, const char* label, float cur, float lo, float hi, int decimals,
	const char* unit, const char* tip, bool enabled, float& out);
// A colour bar that opens to three channel sliders (0..1 values). Returns true when a channel moved.
bool ColourRow(Column& col, const char* id, const char* label, const float cur[3], float out[3]);

} // namespace LookSc
} // namespace Ui
} // namespace Filmmaker
