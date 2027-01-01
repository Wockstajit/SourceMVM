#pragma once

// What the HUDs in this folder share: the glass card they float on, the scope they draw in, a few
// rows, and each HUD's factory for the registry (UiHuds.cpp).
//
// HUDs float over the game picture in both layouts, so their cards wear Viewfinder's glass surface
// whatever layout is active, with the shared type scale and Ink colours.
//
// Engine-free.

#include "../UiHud.h"
#include "../UiDraw.h"
#include "../UiWidgets.h"

#include <vector>

namespace Filmmaker {
namespace Ui {

// The factories, in UiHuds.cpp's drawing order.
Hud* CrosshairHud();      // AimCrosshairHud.cpp
Hud* MovieDirectorHud();  // MovieHud.cpp
Hud* FxDebugHud();        // FxDebugHud.cpp
Hud* TakesLineHud();      // TakesLineHud.cpp
Hud* PrivateMatchHintHud(); // PrivateMatchHintHud.cpp
Hud* BlackoutHintHud();   // BlackoutHintHud.cpp
Hud* CamToastHud();       // CamToastHud.cpp
Hud* ViewportDebugHud();  // ViewportDebugHud.cpp
Hud* MarkerHud();         // MarkerHud.cpp

// Draws in the Viewfinder surface and Camera's gold accent while it lives, then puts the shell's
// scope back, so the widgets inside a HUD card look the same in both layouts.
class HudScope {
public:
	HudScope();
	~HudScope();
private:
	Scope m_saved;
};

// The draw list every display-only HUD draws on: ImGui's background list, under every panel. Studio
// paints its frame on that list too, before the HUDs, and frames the game picture over it; so the
// first HUD each frame leaves a marker there (a no-op callback, HudBackgroundMark) where the HUDs
// begin, and a renderer that draws the picture itself (the mockup's) draws the rest after it.
ImDrawList* HudBackground();
void HudBackgroundMark(const ImDrawList*, const ImDrawCmd*);

// The Viewfinder glass every HUD card floats on. High-contrast scrim + dual rim so HUD cards and
// pills stay legible over both bright skies/snow and dark interiors without GPU backdrop blur.
const Surface& HudSurface();
void GlassCard(ImDrawList* dl, const Rect& r, float alpha = 1.0f);
void GlassPill(ImDrawList* dl, const Rect& r, float alpha = 1.0f, ImU32 accentBorder = 0);

// Unified HUD keycap (MovieHud, TakesLineHud, hint pills): filled chip with hairline border.
float HudKeycapWidth(const char* key);
void HudKeycap(ImDrawList* dl, const Rect& r, const char* key, float alpha = 1.0f);

// Slim 2 px inset progress / decay bar along the bottom edge of a HUD card or pill.
void HudProgressBar(ImDrawList* dl, const Rect& card, float fraction, ImU32 fillColor, float alpha = 1.0f);

// Safe bounding rect inside `game`: enforces edge breathing room and clamps super-ultrawide (>21:9)
// viewports horizontally to a centered 21:9 anchor band while preserving 16:9/16:10 CS2 alignment.
Rect HudSafeRect(const Rect& game, bool clampUltrawide = true);

// Line height of a role's font, in client px.
float LineH(FontRole role);

// Wrapped text: the height it takes in width w, and drawing it from pos. lineGap is the multiple of
// the font size between baselines.
float WrapHeight(FontRole role, const char* text, float w, float lineGap = 1.3f);
void WrapDraw(ImDrawList* dl, FontRole role, ImVec2 pos, float w, ImU32 color, const char* text, float lineGap = 1.3f);

// "label ........ value" across r: the label in Body / Soft, the value in Num, right aligned.
void KvRow(ImDrawList* dl, const Rect& r, const char* label, const char* value, ImU32 valueColor = Ink::Strong,
	FontRole valueRole = FontRole::Num);
// The width a KvRow needs: label, gap, value.
float KvWidth(const char* label, const char* value, FontRole valueRole = FontRole::Num);

// A hairline rule across the card at y, inset by the card padding.
void CardRule(ImDrawList* dl, const Rect& card, float y);

// Keeping clear of the panels. The HUDs draw after the shell's panels each frame, so the windows begun
// this frame are known: PanelRects lists them (Studio's columns and bars, Viewfinder's cards, popups),
// leaving out the HUDs' own windows and a section's overlay over the game picture (it covers most of
// it, and the HUDs sit over it the way they sit over the game).
std::vector<Rect> PanelRects(const Rect& game);
// True while a section's overlay (a window inside the game picture over a quarter of it or more: the Nodes graph, the
// bone picker, Look's scene) is up this frame. The marker card waits behind it rather than show through.
bool OverlayUp(const Rect& game);
// r moved down (step > 0) until it overlaps no panel, staying inside game where it can.
Rect ClearDown(Rect r, const Rect& game, const std::vector<Rect>& panels);
// r moved left until it overlaps no panel.
Rect ClearLeft(Rect r, const Rect& game, const std::vector<Rect>& panels);

// The MOVIE DIRECTOR card's rect this frame (MovieHud.cpp), so the FX squares can sit under it.
// False when the card does not show.
bool DirectorCardRect(PanelCtx& c, const Rect& game, Rect& out);
// The camera marker card's rect (MarkerHud.cpp) if it drew this frame or the last, so the display-only
// HUDs drawn before it can keep clear of it. False while it is closed.
bool MarkerCardRect(Rect& out);
// The Takes line's pill (TakesLineHud.cpp) if it drew this frame, so banners/toasts sit below it.
// False while no take shows.
bool TakesLineRect(Rect& out);
// The speed / FOV toast's pill (CamToastHud.cpp) if it drew this frame. False while hidden.
bool CamToastRect(Rect& out);
// The camera marker prompt banner's rect (MarkerHud.cpp) if it drew this frame or the last, so the
// transient speed / FOV toast ducks under the stationary banner instead of pushing it into the reticle.
void SetMarkerBannerRect(const Rect& r);
bool MarkerBannerRect(Rect& out);

} // namespace Ui
} // namespace Filmmaker
