#pragma once

// Paint primitives of the CS2 native UI: rects, frosted panels, text in the type scale, captions and
// vector icons. The widgets (UiWidgets.h) and panels are built from these; nothing else draws.
//
// Engine-free.

#include "UiTheme.h"

#include <imgui.h>

#include <cstdint>

namespace Filmmaker {
namespace Ui {

// Texture ids both renderers (D3D11 in game, WebGL in the mockup) understand.
enum : uint64_t {
	kTexNone = 0,
	kTexFont = 1,      // the font atlas, single channel (alpha)
	kTexBackdrop = 2,  // the blurred game frame behind the panels
	kTexFirstImage = 16, // images registered by the host (icons, thumbnails)
	kTexFirstShot = 0x1000000, // parts of the game frame the host kept (the animation rows' small players)
};

// Pictures the host loads on request, such as the econ thumbnails of the Customize grid. A panel asks
// by key (the catalog's image path) every frame it shows one: the answer is the picture's texture id
// once it is loaded, 0 while it loads or when there is none (the panel draws its placeholder). The
// host decodes off the frame; with no source set (a test) every answer is 0.
struct ImageInfo {
	uint64_t texture = 0;
	int w = 0, h = 0;
};
using ImageSource = ImageInfo (*)(const char* key);
void SetImageSource(ImageSource source);
ImageInfo RequestImage(const char* key);

struct Rect {
	ImVec2 min, max;
	Rect() = default;
	Rect(ImVec2 a, ImVec2 b) : min(a), max(b) {}
	Rect(float x0, float y0, float x1, float y1) : min(x0, y0), max(x1, y1) {}
	float W() const { return max.x - min.x; }
	float H() const { return max.y - min.y; }
	ImVec2 Center() const { return ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f); }
	bool Valid() const { return max.x > min.x && max.y > min.y; }
	bool Contains(ImVec2 p) const { return p.x >= min.x && p.x < max.x && p.y >= min.y && p.y < max.y; }
	Rect Inset(float dx, float dy) const { return Rect(min.x + dx, min.y + dy, max.x - dx, max.y - dy); }
	Rect Inset(float d) const { return Inset(d, d); }
	static Rect XYWH(float x, float y, float w, float h) { return Rect(x, y, x + w, y + h); }
};

// Where the blurred game frame comes from, so a panel samples the part of it that lies behind it.
// The frame is cover-fitted to the screen: in Viewfinder the source is the whole screen; in Studio it
// is the viewer, enlarged behind the panels. Set by the shell every frame.
void SetBackdrop(ImVec2 screenSize, float sourceAspect, bool available);
bool BackdropAvailable();
ImVec2 BackdropUv(ImVec2 screenPos);

// A frosted panel: the blurred game frame behind r, dimmed by the surface, under the panel fill and
// its border. corners as ImDrawFlags_RoundCorners*. Viewfinder panels also cast a soft shadow.
void FrostedPanel(ImDrawList* dl, const Rect& r, const Surface& s, float radius, ImDrawFlags corners = 0,
	ImU32 fill = 0, bool border = true);

// The blurred frame alone over r (Studio's canvas around the viewer), dimmed by dim (0..1).
void BackdropFill(ImDrawList* dl, const Rect& r, float dim, float radius = 0.0f, ImDrawFlags corners = 0);

// A soft drop shadow under a floating rect.
void Shadow(ImDrawList* dl, const Rect& r, float radius, float spread, ImU32 color);

// An elevated dark surface (dropdowns, popups, tooltips): optional shadow, s.popup fill,
// structural border, and optional 1px top specular rim highlight.
void ElevatedSurface(ImDrawList* dl, const Rect& r, const Surface& s, float radius, bool shadow = true,
	bool topRim = true);

// Keyboard focus indicator (WCAG 2.4.13: >=2px solid perimeter, >=3:1 contrast, outward offset).
// color == 0 defaults to Ink::FocusRing (matches Surface::focusRing).
void FocusRing(ImDrawList* dl, const Rect& r, float radius, ImU32 color = 0);

// Text in a role of the type scale. Sizes are the font's own (fonts are built at the UI scale).
ImVec2 TextSize(FontRole role, const char* text, const char* end = nullptr);
void Text(ImDrawList* dl, FontRole role, ImVec2 pos, ImU32 color, const char* text, const char* end = nullptr);
// Text placed in r: align 0 left, 0.5 centre, 1 right; vertically centred.
void TextIn(ImDrawList* dl, FontRole role, const Rect& r, ImU32 color, const char* text, float align = 0.0f);
// Text whose digits each take the role's widest digit's width, so a number that keeps changing (a
// running time in a pill) holds its width in a role without tabular figures. Other characters keep
// their own width. Num, NumSmall and Clock already have tabular figures: use them where they fit.
float TabularTextWidth(FontRole role, const char* text);
void TabularText(ImDrawList* dl, FontRole role, ImVec2 pos, ImU32 color, const char* text);
// Tabular text placed in r: align 0 left, 0.5 centre, 1 right; optically vertically centred.
void TabularTextIn(ImDrawList* dl, FontRole role, const Rect& r, ImU32 color, const char* text, float align = 1.0f);

// Captions are drawn upper case with tracking (1.3 px at 1080p; 1.6 in Viewfinder's status card).
float CaptionWidth(const char* text, float tracking = 1.3f, FontRole role = FontRole::Caption);
void Caption(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text, float tracking = 1.3f,
	FontRole role = FontRole::Caption);

// Upper-cases UTF-8 text (Latin, Latin-1, Latin Extended-A, Greek, Cyrillic; other scripts are left
// as they are) into out, at most outSize bytes including the terminator.
void ToUpper(const char* text, char* out, int outSize);

// For text that comes from the user or a demo (names, paths) and can be longer than any layout: the
// longest prefix that fits in maxW with an ellipsis, written to out. UI copy is never shortened; its
// layout makes room instead.
const char* Ellipsize(FontRole role, const char* text, float maxW, char* out, int outSize);
// Middle-ellipsis for file paths, demo names and IDs so both the start and filename/extension stay readable.
const char* EllipsizeMiddle(FontRole role, const char* text, float maxW, char* out, int outSize);

// Breaks text into lines no wider than maxW: at spaces and newlines, after '_', '-' or '/' inside a
// long name (clip and model names are one snake_case word), and inside a word only when the word alone
// is wider than a line. Writes at most maxLines lines as [starts[i], ends[i]) and returns how many it
// wrote; more, when given, says whether text was left over.
int WrapLines(FontRole role, const char* text, float maxW, const char** starts, const char** ends, int maxLines,
	bool* more = nullptr);

// Vector icons: Lucide glyphs (lucide.dev) on their 24-unit grid with round strokes, `stroke` units wide
// (Lucide's own weight is 2), scaled to `size` pixels around `center`. The geometry is generated into
// UiIconsLucide.inc by Automation/ui/gen-lucide-icons.mjs, which also holds the enum-to-glyph mapping.
// Diamond, Circle and Dot are the timeline's plain marker shapes, drawn by hand.
enum class Icon : uint8_t {
	Path, Follow, SceneKeys, Player, Camera, Look, Effects, Nodes, Ragdolls, Bots, Render,
	Search, Play, Pause, SkipBack, SkipForward, StepBack, StepForward,
	ChevronLeft, ChevronRight, ChevronUp, ChevronDown, Close, Plus, Minus, Gear, Eye, EyeOff,
	Expand, Grip, Check, Trash, Undo, Redo, Lock, Unlock, Folder, Layout, Info, Warning, Pin,
	Diamond, Circle, Dot, Count
};
// Semantic Lucide icon stroke weights paired to adjacent text weight (400 vs 500-700).
constexpr float kIconStrokeRegular = 1.75f;
constexpr float kIconStrokeStrong = 2.0f;

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 color, float stroke = 2.0f);

// A keyframe diamond (filled, or an outline).
void Diamond(ImDrawList* dl, ImVec2 center, float halfDiag, ImU32 color, bool filled = true, float thickness = 1.5f);

} // namespace Ui
} // namespace Filmmaker
