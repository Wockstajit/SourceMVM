#pragma once

// Config › Ragdolls: what the section's files share. The section (RagdollsSection.cpp) owns the card
// list, the head, the status and the tab footer; the card bodies live in RagdollsCards.cpp and the
// per-player death animation picker in RagdollsPicker.cpp.
//
// The rows are the ones ConfigCameraUi.h builds (value rows, switch rows) and the Render helpers
// (RenderCommon.h: ChoiceRow, SubCaption, WrapText); the few controls the shared set does not have
// (the body map and its list, the team player cells, the preview card) are written in
// RagdollsPicker.cpp from the same primitives.
//
// Engine-free.

#include "ConfigCameraUi.h"
#include "RenderCommon.h"

#include "../Model/RagdollsModel.h"

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {
namespace Rag {

using M = RagdollsModel;

constexpr const char* kDot = " \xC2\xB7 ";

enum Card { kDeathAnim = 0, kNervous, kWeapon, kPhysics, kActing, kCardCount };

// "<base> on" or "<base> off", whichever flips cur: the way the Panorama switches sent their command.
inline const char* Flip(const char* base, bool cur) { return Fmt("%s %s", base, cur ? "off" : "on"); }

// ---------------------------------------------------------------------------------------------- cards

// One card body each. The PER-PLAYER ANIMATIONS button of the death animations card sets openPicker.
void DeathAnimCard(PanelCtx& c, Column& col, bool& openPicker);
void NervousCard(PanelCtx& c, Column& col);
void DeathWeaponCard(PanelCtx& c, Column& col);
void PhysicsCard(PanelCtx& c, Column& col);
void ActingCard(PanelCtx& c, Column& col);

// What a card says about itself in the list and the head (the Panorama rail summaries).
std::string DeathAnimSummary(const M& m);
std::string NervousSummary(const M& m);
std::string DeathWeaponSummary(const M& m);
std::string PhysicsSummary(const M& m);
std::string ActingSummary(const M& m);

// The death animations card's note ("449 clips. Hit location and direction pick the clip. ..."), "" while off.
std::string DeathAnimInfo(const M& m);
// The nervous system card's note ("Armed: ...", "Reacting: 2."), often "".
std::string NervousInfo(const M& m);

// ---------------------------------------------------------------------------------------------- picker

// The per-player death animation picker (ConfigHudDeathAnimPickerJs.h). While it is open the section's
// list holds the clip library, a page at a time, and the inspector holds the selected clip, the players
// to assign it to and the filters. Its UI state (selected player and clip, filters, page) lives here
// for as long as the section does, so a layout switch keeps it.
class Picker {
public:
	bool IsOpen() const { return m_open; }
	// Opens (asking for the clip catalog when the model has none) or closes.
	void SetOpen(PanelCtx& c, bool open);
	// Follows the panel flag "config.ragdolls.picker" (a capture's --flag, `mirv_filmmaker ui flag`).
	void Sync(PanelCtx& c);
	// Layered Esc: clears active search first, then closes the picker.
	bool Escape(PanelCtx& c);
	void ClearFilters();

	// The list head: "1–10 OF 449 CLIPS", and the page arrows.
	const char* ListTitle(PanelCtx& c);
	float ListActionsWidth();
	void ListActions(PanelCtx& c, const Rect& r);
	// The page of clips. Returns the content height.
	float List(PanelCtx& c, const Rect& area, float scroll);

	void Head(PanelCtx& c, InspectorHead& h);
	float HeadActionsWidth();
	void HeadActions(PanelCtx& c, const Rect& r);
	void Inspector(PanelCtx& c, Column& col);
	// The status line: the selected player and what they play.
	void Status(PanelCtx& c, StatusLine& s);

private:
	void Refresh(const M& m);
	const M::Player* SelectedPlayer(const M& m);
	const M::Clip* FindClip(const M& m, const std::string& name) const;
	bool Filtering() const;
	void SetFilter(int& filter, int value);
	void Scroll(int delta);
	void PreviewCard(PanelCtx& c, Column& col);
	void PlayersGroup(PanelCtx& c, Column& col);
	void AreaGroup(PanelCtx& c, Column& col);
	void FilterGroup(PanelCtx& c, Column& col);
	std::string Note(const M& m);

	bool m_open = false;
	std::string m_playerKey;
	std::string m_clip;
	std::string m_hover;            // the clip under the mouse: the preview shows it first
	// Filters: indices into the tables in RagdollsPicker.cpp, 0 = All.
	int m_fSource = 0, m_fStance = 0, m_fWeapon = 0, m_fArea = 0;
	char m_search[64] = {};
	int m_top = 0;                  // the first clip of the page
	// Double-click quick-assign on clip rows.
	std::string m_lastClick;
	double m_lastClickAt = -10.0;
	// The filtered list, rebuilt when the library, a filter or the search changes.
	std::vector<int> m_filtered;
	std::vector<int> m_areaCounts;  // clips per area under the other filters, by area index
	std::string m_sig;
	std::string m_title, m_headTitle, m_headSummary, m_headline, m_detail;
};

} // namespace Rag
} // namespace Ui
} // namespace Filmmaker
