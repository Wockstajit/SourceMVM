#pragma once

// Config › Look's scene cards, which LookSection.cpp hands to these functions:
//
//   Objects   SCENE OBJECTS: the outliner of everything placed (CS2 props, the Environment's lights
//             and meshes, camera objects) with groups, eye / camera / lock, the asset and light
//             pages, and the selected object's inspector.
//   HeatMap   ROUND HEAT MAP.
//   Map       MAP: the alternative environment's view.
//
// LookSection.cpp owns the section, its card list and every other card; it calls the functions
// below for these three cards and never draws their rows itself. Implemented in LookScene*.cpp.
// They read Model::sceneObjects.
//
// Engine-free.

#include "../UiSection.h"

#include <cstdint>
#include <string>

namespace Filmmaker {
namespace Ui {

// Config › Look's 9 clean cards, in list order. The panel value "config.look.card" holds the
// selected one. Presets is first; Ray Tracing consolidates lighting, sky, sun, HDRI/skybox,
// exposure and tone mapping; Fog and Weather own all fog and weather controls respectively.
enum class LookCard : int { Presets, RayTracing, Color, Fog, Weather, Objects, EventFx, HeatMap, Map, Count };
// Shows Config › Look with that card selected, from any section.
void OpenLookCard(PanelCtx& c, LookCard card);

struct LookModel;
namespace Look {
void RayTracingCard(PanelCtx& c, Column& col);
std::string RayTracingSummary(const LookModel& m);
} // namespace Look

enum class LookSceneCard : uint8_t { Objects, HeatMap, Map };

// The card's name in the list, English (T() at draw): "Scene objects".
const char* LookSceneCardTitle(LookSceneCard card);
// The list row's second line, already translated: "4 objects · 1 hidden".
std::string LookSceneCardSummary(PanelCtx& c, LookSceneCard card);
// The card's on/off switch in the list, for cards that have one. Returns false when it has none.
bool LookSceneCardSwitch(PanelCtx& c, LookSceneCard card, bool& on);
// Queues the command that turns the card on or off (only for cards whose LookSceneCardSwitch is true).
void LookSceneCardSetOn(PanelCtx& c, LookSceneCard card, bool on);

// The inspector while the card is selected.
void LookSceneHead(PanelCtx& c, LookSceneCard card, InspectorHead& h);
float LookSceneHeadActionsWidth(PanelCtx& c, LookSceneCard card);
void LookSceneHeadActions(PanelCtx& c, LookSceneCard card, const Rect& r);
void LookSceneInspector(PanelCtx& c, LookSceneCard card, Column& col);
void LookSceneStatus(PanelCtx& c, LookSceneCard card, StatusLine& s);
int LookSceneShortcuts(PanelCtx& c, LookSceneCard card, const Shortcut*& out);

// Drawn over the game picture while Config › Look is the section, whichever card is selected: the
// object gizmos and picking, the heat map, the map view. Same contract as Section::Overlay.
void LookSceneOverlay(PanelCtx& c, const Rect& game);
// Section::Escape and Section::Leave for Config › Look: Esc ends a placement, a paint, a drag, move
// arrows or the map view; leaving the section ends a placement or a paint.
bool LookSceneEscape(PanelCtx& c);
void LookSceneLeave(PanelCtx& c);

} // namespace Ui
} // namespace Filmmaker
