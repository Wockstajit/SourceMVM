#pragma once

// The shell: the one top-level frame of the native UI. It owns which layout and workspace are up and
// lays the sections (UiSection.h) out in Studio (B) or Viewfinder (C). Switching layouts changes only
// this frame; the model, the actions, every section and its saved state stay as they are, so nothing
// is lost or reset by a switch.
//
// Engine-free. The host calls Frame() between ImGui::NewFrame and ImGui::Render and persists
// ShellState when its revision changes.

#include "UiModel.h"
#include "UiActions.h"
#include "UiDraw.h"

#include <string>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {

struct PanelCtx;
struct Shortcut;
class Section;

// A Viewfinder panel's place, in 1080p px from the screen's top left; x < 0 means the default spot.
struct Placement {
	float x = -1.0f, y = -1.0f;
	bool Custom() const { return x >= 0.0f && y >= 0.0f; }
};

struct ShellState {
	Layout layout = Layout::Studio;
	bool open = false;                       // a workspace is up (false: only the HUDs draw, UiHud.h)
	Workspace workspace = Workspace::Camera;
	std::string section[kWorkspaceCount];    // the selected section of each workspace
	std::unordered_map<std::string, bool> flags;
	std::unordered_map<std::string, float> values;

	// Viewfinder (the private-match test layout shares the dock, list, inspector and timeline places)
	Placement status, dock, list, inspector, timeline;
	bool timelineExpanded = false;           // the full timeline instead of the round strip
	bool listOpen = true;                    // the list flyout beside the inspector card

	// Preferences
	float uiSize = 1.0f;                     // 0.75 .. 1.5
	bool reducedMotion = false;

	// Transient (not saved)
	char search[160] = {};
	bool focusSearch = false;
	int timelineKeys = 0;                    // the keys the timeline takes this frame (UiTimeline.h TimelineTakesKey)
	std::string pendingGroup;                // target group id queued by NavigateTo(); resolved & cleared by Shell::Frame
	int pendingGroupFrames = 0;              // TTL (max 3 frames) so stale/missing ids auto-expire cleanly

	unsigned revision = 0;                   // bumped by every change worth saving
	void Touch() { ++revision; }
};

// Resets Viewfinder/Live floating card placements, Studio/Viewfinder splitter sizes (-1 sentinel),
// and Studio/Viewfinder panel collapse flags back to defaults.
void ResetLayout(ShellState& st);

class Shell {
public:
	void Frame(const Model& m, Actions& act, ShellState& st);

	// After Frame: where the game picture should be. Studio frames it in the viewer, so the host
	// scales the engine viewport into this rect; Viewfinder returns the whole screen.
	Rect GameRect() const { return m_gameRect; }
	bool GameFramed() const { return m_gameFramed; }
	// True when the UI covers anything this frame (the host keeps CS2's own mouse-look off it).
	bool Visible() const { return m_visible; }

private:
	void Studio(PanelCtx& c);
	void Viewfinder(PanelCtx& c);
	// An offline private match (ShellModel::Context::Live), whatever the layout: the test layout. A
	// test bar (the map, what the bots are doing, the record and play loop, Loop, who has the mouse), a
	// dock of Config's sections in the order testers use them, a takes card that stays up beside
	// whichever section is open, and the section's inspector and list as floating cards over the full
	// game. Every card is dragged by its empty space and keeps its place. No demo control anywhere; a section's own timeline (the Scene Editor's) is
	// the only timeline.
	void Live(PanelCtx& c);
	// The floating cards Viewfinder and Live share. TimelineCard returns its rect; ownOnly draws only a
	// section's own timeline (an empty rect at the screen's bottom when the section has none).
	// InspectorCards draws the inspector card and its list flyout between `topY` and `bottom`,
	// nudging any stale saved card placement clear of `avoidBar` (when not actively dragged).
	Rect TimelineCard(PanelCtx& c, Section* sec, bool ownOnly);
	void InspectorCards(PanelCtx& c, Section* sec, float topY, float bottom, const Rect& avoidBar, const Shortcut* keys, int nKeys);
	// The parts both layouts share.
	void Search(PanelCtx& c, const Rect& field, const char* hint);
	void DisplayPopup(PanelCtx& c, const Rect& anchor);
	void PresetsPopup(PanelCtx& c, const Rect& anchor);
	void ResetAllPopup(PanelCtx& c, const Rect& anchor);
	void Keys(PanelCtx& c);
	void DrawHuds(PanelCtx& c);

	Rect m_gameRect;
	bool m_gameFramed = false;
	bool m_visible = false;
	bool m_renderShown = false;   // what the render feature was last told (render open|close)
	Section* m_shown = nullptr;   // the section that showed last frame (Section::Leave when it changes)
	// Content heights measured last frame, so floating cards can fit their content.
	float m_inspectorH = 0.0f;
	float m_listH = 0.0f;
	float m_deckH = 0.0f;         // the test layout's takes card body
	int m_searchPick = 0;
	bool m_searchTyping = false;  // the search field had the keyboard last frame
	bool m_openPresets = false;   // deferred open of Config presets popup (e.g. from Ctrl+K search)
	bool m_openResetAll = false;  // deferred open of Reset All confirmation popup (e.g. from Ctrl+K search)
	Workspace m_beforeRender = Workspace::Camera; // where Esc goes back to from Render
	// Viewfinder status card width memory per section, so changing text does not oscillate width.
	std::string m_statusFor;
	float m_statusMax = 0.0f;     // 1080p px
	// The config presets popup: the name being typed, and the preset whose Load or Delete waits for a yes.
	char m_presetName[49] = {};
	std::string m_presetAsk;
	bool m_presetAskDelete = false;
};

} // namespace Ui
} // namespace Filmmaker
