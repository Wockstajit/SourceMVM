#pragma once

// A section is one thing a workspace edits: Camera › Path, Camera › Follow, Config › Look, ... Both
// layouts draw the same sections; they differ only in where each part goes:
//
//   part        Studio (B)                       Viewfinder (C)
//   rail item   the 72 px rail                   the floating dock
//   list        the outliner column              the flyout beside the inspector card
//   head        the inspector's title block      the inspector card's title block
//   inspector   the inspector column             the inspector card
//   status      the viewer toolbar's line        the status card, top left
//   shortcuts   the outliner's foot              the hint line under the inspector card
//
// So a section is written once, against Column and the widgets, and never asks which layout it is
// in. Group() is the one place that frames content differently per layout.
//
// Engine-free.

#include "UiActions.h"
#include "UiModel.h"
#include "UiText.h"
#include "UiWidgets.h"

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

struct ShellState;
enum class TimelineMode : uint8_t;   // UiTimeline.h

// The name prefix of a section's window over the game picture ("##gameview_lookscene") that holding
// the right button should look around through, as on the bare picture: the host passes that press to
// the game, and a short one still reaches the window as a click.
constexpr char kGameViewWindow[] = "##gameview";

// What a section draws with.
struct PanelCtx {
	const Model& m;
	Actions& act;
	ShellState& ui;

	// UI-only state kept per id across frames and saved with the shell (open groups, pages, the
	// values of controls that only feed a later command, like the dolly zoom's duration).
	bool& Flag(const char* id, bool initial);
	float& Value(const char* id, float initial);
};

struct InspectorHead {
	const char* caption = "";        // "SELECTED CAMERA KEY"
	const char* title = "";          // "Key 4 of 4"
	const char* titleNote = nullptr; // "· tick 43100"
	const char* summary = nullptr;   // "Key 4 of 4 · smooth · no ease · constant ×1.00"
};

struct StatusLine {
	const char* mode = "";           // "PATH CAMERA"
	const char* badge = nullptr;     // "PREVIEW"
	const char* headline = "";       // "Key 4 / 4"
	const char* headlineNote = nullptr; // "tick 43100"
	const char* detail = nullptr;    // "FOV 36.5 · Roll −161.7° · Smooth"
};

struct Shortcut {
	const char* keys[3];
	int nKeys;
	const char* action;              // English; T() at draw
};

// One sub-tab over the inspector: its label and the ids of the groups it shows, a space between them.
struct InspectorTab {
	const char* label;               // English; T() at draw
	const char* groups;              // "render.range render.camera"
	const char* find = nullptr;      // search words of the shell's list that lead here, English, ';' between them
};

class Section {
public:
	virtual ~Section() = default;

	virtual Workspace Space() const = 0;
	virtual const char* Key() const = 0;    // "camera.path": saved and searched
	virtual const char* Label() const = 0;  // English, T() at draw: "Path"
	virtual Icon RailIcon() const = 0;
	virtual bool RailBottom() const { return false; }

	// The list. HasList false: the inspector stands alone (the layouts close the gap).
	virtual bool HasList(PanelCtx&) { return false; }
	virtual const char* ListTitle(PanelCtx&) { return T(Label()); }
	virtual const char* ListNote(PanelCtx&) { return nullptr; }     // "4 keys"
	virtual float ListActionsWidth(PanelCtx&) { return 0.0f; }
	virtual void ListActions(PanelCtx&, const Rect&) {}              // "+ Add"
	// Draws the list into area, scrolled by scroll; returns the content height.
	virtual float List(PanelCtx&, const Rect& /*area*/, float /*scroll*/) { return 0.0f; }

	virtual void Head(PanelCtx&, InspectorHead&) = 0;
	virtual float HeadActionsWidth(PanelCtx&) { return 0.0f; }
	virtual void HeadActions(PanelCtx&, const Rect&) {}
	virtual void Inspector(PanelCtx&, Column&) = 0;
	// The inspector's sub-tabs, for a section (or the card picked in its list) with more groups than fit on
	// a screen. The shell draws them under the head, where they stay while the rows scroll, and Group()
	// draws only the groups of the picked tab; a group no tab names is not drawn, so a list picked by state
	// can leave out what does not apply. Rows outside any group show on every tab. Fewer than two
	// tabs: no strip, and every group in one column.
	virtual int Tabs(PanelCtx&, const InspectorTab*& out) { out = nullptr; return 0; }
	// A section whose list picks a card (kept as "<Key()>.card"): the search words that lead to card i,
	// English, ';' between them, "" for none besides its tabs' own; nullptr past the last card.
	virtual const char* CardWords(int /*card*/) { return nullptr; }

	virtual void Status(PanelCtx&, StatusLine&) {}
	virtual int Shortcuts(PanelCtx&, const Shortcut*& out) { out = nullptr; return 0; }

	// Drawn over the game picture after the panels (the follow camera's bone picker). game is
	// Shell::GameRect(): Studio's viewer frame, or the whole screen in Viewfinder. A section that takes
	// input there opens its own window over game, behind the Viewfinder cards. Name that window with
	// kGameViewWindow when holding the right button on it should still look around.
	virtual void Overlay(PanelCtx&, const Rect& /*game*/) {}

	// A section with a timeline of its own (the scene editor's actor tracks) draws it in the shell's
	// timeline slot while it is selected, in place of the camera timeline. Same slot, same mode
	// (UiTimeline.h: Docked in Studio, Slim or Expanded in Viewfinder), so both layouts keep their shape.
	virtual bool OwnsTimeline(PanelCtx&) { return false; }
	virtual void Timeline(PanelCtx&, const Rect& /*area*/, TimelineMode /*mode*/) {}

	// Esc while the section shows and no popup is open, before the shell clears the search or closes
	// the UI. True when the section used the press (ended a placement, a paint, a drag): the shell then
	// does nothing else with it.
	virtual bool Escape(PanelCtx&) { return false; }
	// The section stops showing: another section or workspace was picked, or the UI closed. End any
	// tool that would otherwise keep running unseen (placing, painting, a held drag).
	virtual void Leave(PanelCtx&) {}
};

// Every section, in rail order (UiSections.cpp).
const std::vector<Section*>& Sections();
Section* FindSection(const char* key);
Section* FirstSection(Workspace workspace);

// A titled group of rows. primary groups are what the section is about; secondary ones are used
// less (Dolly zoom, the key table).
//   on a sub-tab  a caption with a rule, always open; a tab's only group has no caption, since the tab
//                 already names it. A group of another tab draws nothing.
//   without tabs  a primary group is a caption with a rule and is always open; a secondary group is a
//                 drawer row ("Dolly zoom   3.0 s · 50% travel  ›") that opens in place.
// Returns true when the group's rows should be drawn.
bool Group(PanelCtx& c, Column& col, const char* id, const char* title, bool primary, const char* summary = nullptr);

// Whether a group belongs to the tab being drawn (always true without tabs).
bool GroupOnTab(const char* id);

// Brings a group on screen: picks its sub-tab, or opens its drawer.
void ShowGroup(PanelCtx& c, const char* id);

// Picks the card and the sub-tab a search word leads to, when the section has one for it.
void ShowTabFor(PanelCtx& c, Section& sec, const char* word);

// Switches workspace + section cleanly, sets optional card index ("<sectionKey>.card"), and queues
// groupId on ShellState::pendingGroup so target sub-tabs resolve safely even if activated on next frame.
bool NavigateTo(PanelCtx& c, const char* sectionKey, const char* groupId = nullptr, int cardIndex = -1);

// The shell's side of the sub-tabs. InspectorTabs measures and draws the strip at the top of `area` (draw
// false: only measures) and returns its height, 0 without tabs. Between BeginTabs and EndTabs, Group()
// keeps to the picked tab; BeginTabs returns the id the tab's scroll position is kept under.
float InspectorTabs(PanelCtx& c, Section& sec, const Rect& area, bool draw);
const char* BeginTabs(PanelCtx& c, Section& sec);
void EndTabs();

} // namespace Ui
} // namespace Filmmaker
