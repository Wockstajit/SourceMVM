#pragma once

// Design tokens of the CS2 native UI (Docs/ui/native-ui.md). One palette, one type scale and one set
// of metrics serve both layouts:
//
//   Studio      (B, the default) docked panels around a framed viewer, over a blurred, darkened copy
//               of the game frame.
//   Viewfinder  (C) the game full screen, with floating glass panels the user can move.
//
// The layouts differ only in their Surface: how a panel and a control are shaped and filled. Text
// colours, accents, the type scale, row heights and motion are the same in both, so a control reads
// and behaves the same wherever it is drawn. Values are 1080p pixels; Scale() turns them into
// client pixels.
//
// Engine-free: the game build and the browser mockup compile it.

#include <imgui.h>

#include <cstdint>

namespace Filmmaker {
namespace Ui {

enum class Layout : uint8_t { Studio = 0, Viewfinder = 1 };

// The workspaces the top bar (Studio) and the command bar (Viewfinder) switch between.
enum class Workspace : uint8_t { Camera = 0, Config = 1, Render = 2 };
constexpr int kWorkspaceCount = 3;

// #rrggbb (and an alpha) in ImGui's packed colour order.
constexpr ImU32 Rgb(uint32_t rgb, uint32_t alpha = 255) {
	return ((alpha & 0xFFu) << IM_COL32_A_SHIFT) | (((rgb >> 16) & 0xFFu) << IM_COL32_R_SHIFT)
		| (((rgb >> 8) & 0xFFu) << IM_COL32_G_SHIFT) | ((rgb & 0xFFu) << IM_COL32_B_SHIFT);
}

// The colour with its alpha multiplied by f (0..1): fades and disabled states.
inline ImU32 Fade(ImU32 c, float f) {
	if (f <= 0.0f) return c & ~IM_COL32_A_MASK;
	if (f >= 1.0f) return c;
	const ImU32 a = (ImU32)((float)((c & IM_COL32_A_MASK) >> IM_COL32_A_SHIFT) * f + 0.5f);
	return (c & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

// Linear blend of two colours, t in 0..1 (hover and state transitions).
inline ImU32 Mix(ImU32 a, ImU32 b, float t) {
	if (t <= 0.0f) return a;
	if (t >= 1.0f) return b;
	auto ch = [&](int shift) {
		const float x = (float)((a >> shift) & 0xFF), y = (float)((b >> shift) & 0xFF);
		return ((ImU32)(x + (y - x) * t + 0.5f) & 0xFF) << shift;
	};
	return ch(IM_COL32_R_SHIFT) | ch(IM_COL32_G_SHIFT) | ch(IM_COL32_B_SHIFT) | ch(IM_COL32_A_SHIFT);
}

// Text, shared by both layouts. Halation-free cool-slate ramp passing Dual APCA + WCAG 2.2 AA.
namespace Ink {
constexpr ImU32 Strong = Rgb(0xedeff2);       // titles, selected items, values (L=0.951)
constexpr ImU32 Body = Rgb(0xe2e5ea);         // labels on controls, list names (L=0.921)
constexpr ImU32 Soft = Rgb(0xcdd2da);         // row labels (L=0.861, |Lc|>=75)
constexpr ImU32 Muted = Rgb(0xb1b8c4);        // captions, secondary lines, idle tabs (|Lc|>=60)
constexpr ImU32 Faint = Rgb(0x959da9);        // hints, placeholders, key caps' notes (|Lc|>=47)
constexpr ImU32 Danger = Rgb(0xff9b9b);       // destructive labels (|Lc|>=60 dark & bright)
constexpr ImU32 DangerLine = Rgb(0xff7b7b, 0x99); // destructive outlines (>=3:1)
constexpr ImU32 DangerTint = Rgb(0xff6b6b, 0x24); // subtle translucent danger wash (badges/hover)
constexpr ImU32 DangerSolid = Rgb(0xc23535);      // opaque solid destructive CTA fill (4.73:1 WCAG AA / Lc -70.7 w/ Ink::Strong)
constexpr ImU32 Warn = Rgb(0xf0b64a);
constexpr ImU32 WarnTint = Rgb(0xf0b64a, 0x24);
constexpr ImU32 Ok = Rgb(0x5fd08a);
constexpr ImU32 OkTint = Rgb(0x5fd08a, 0x24);
constexpr ImU32 OnFill = Rgb(0x101216);       // text and outlines on a light or coloured fill
constexpr ImU32 FocusRing = Rgb(0xf5b041, 0xf2);  // WCAG 2.4.13 >=3:1 keyboard focus outline
} // namespace Ink

// White at an alpha: hover washes, faint fills and rules drawn over any surface.
constexpr ImU32 Wash(uint32_t alpha) { return Rgb(0xffffff, alpha); }

// Colours that carry meaning, the same in both layouts.
namespace Tone {
constexpr ImU32 TeamT = Rgb(0xe0b861);       // Terrorists
constexpr ImU32 TeamCt = Rgb(0x7fb2e5);      // Counter-Terrorists
constexpr ImU32 TeamNone = Rgb(0xaeb4bc);    // spectators, unassigned
constexpr ImU32 Gun = Rgb(0x62d3e8);         // weapon attach points
constexpr ImU32 Environment = Rgb(0x5fd0c0); // the added renderer's passes (Look's environment cards)
constexpr ImU32 Chip = Rgb(0x0c0e12, 0xe0);  // dark chips drawn over the game picture (name tags, hints)
constexpr ImU32 HudScrim = Rgb(0x0d1015, 0xde);   // high-contrast dark scrim over bright 3D maps
constexpr ImU32 HudOutline = Rgb(0x080a0e, 0xe6); // 1px contrast rim for world-space markers/text
constexpr ImU32 Stage = Rgb(0x11151b);            // ModelStageJs.h '#11151bff' backdrop
inline ImU32 Team(int team) { return team == 2 ? TeamT : (team == 3 ? TeamCt : TeamNone); }
} // namespace Tone

// The coloured edge a card wears in a Config list, by what the card drives.
namespace Edge {
constexpr ImU32 View = Rgb(0x80bdff);        // the view itself (smooth view, handheld, depth of field)
constexpr ImU32 Recoil = Rgb(0xe8b339);
constexpr ImU32 Bob = Rgb(0x5fd0c0);
constexpr ImU32 Viewmodel = Rgb(0xc9a0ff);
constexpr ImU32 Flare = Rgb(0xffb36b);
constexpr ImU32 Rain = Rgb(0x6fb7ff);
} // namespace Edge

// Each workspace has one accent. Selected tabs, primary buttons, slider fills and switches use it, so
// the colour says where you are.
struct Accent {
	ImU32 base;  // fills, the selected tab's text, slider fill
	ImU32 tint;  // selected rows and tabs: the accent at low alpha over the surface
	ImU32 ink;   // text on a base fill (primary buttons, the selected key chip)
};
const Accent& AccentFor(Workspace workspace);

// Single unmistakable Primary CTA accent (SourceMVM Gold) used for ButtonKind::Primary across all
// workspaces (including Render), keeping workspace chrome separate from the main commit action.
const Accent& PrimaryAccent();
inline ImU32 AccentHover(const Accent& a) { return Mix(a.base, Rgb(0xffffff), 0.14f); }
inline ImU32 AccentPressed(const Accent& a) { return Mix(a.base, Rgb(0x000000), 0.14f); }
inline ImU32 AccentLine(const Accent& a) { return Fade(a.base, 0.72f); }

// Concentric border radius helper: R_inner = max(minR, R_outer - pad).
constexpr float InnerRadius(float outer, float pad, float minR = 0.0f) {
	return (outer - pad) > minR ? (outer - pad) : minR;
}

// How one layout shapes and fills its panels and controls.
struct Surface {
	ImU32 canvas;        // behind everything the panels do not cover (Studio's frame around the viewer)
	ImU32 bar;           // the top bar and the rail (Studio)
	ImU32 panel;         // panel fill, drawn over the blurred game frame
	ImU32 panelLine;     // panel border / divider
	ImU32 line;          // section rules inside a panel
	ImU32 lineFaint;     // row rules (timeline lanes, lists)
	ImU32 field;         // sunken fields: segmented tracks, steppers, dropdowns, the search box
	ImU32 fieldLine;
	ImU32 control;       // a plain button
	ImU32 controlLine;
	ImU32 controlHover;
	ImU32 segOn;         // the chosen segment of a segmented control
	ImU32 segOnInk;
	ImU32 segInk;
	ImU32 keycap;        // shortcut key caps
	ImU32 track;         // slider track, switch track when off
	float panelRadius;
	float controlRadius;
	float segRadius;     // outer radius of a segmented track (pill in Viewfinder)
	float segInnerRadius;
	float controlH;      // button height
	float backdropDim;   // multiplier on the blurred game behind a panel (0 black .. 1 untouched)
	bool panelShadow;    // floating panels cast a soft shadow (Viewfinder)
	// Appended elevation, focus, and concentric radius tokens (strictly after existing fields):
	ImU32 well;          // sunken container fill (TabStrip, SearchField, scroll wells)
	ImU32 card;          // Tier-1 card/drawer surface inside a panel
	ImU32 cardHover;     // card hover fill
	ImU32 popup;         // elevated dropdown/tooltip/popover fill (+0.04 L over panel)
	ImU32 topRim;        // 1px dark-mode top specular rim highlight
	ImU32 focusRing;     // >=3:1 WCAG 2.4.13 keyboard focus indicator
	float cardRadius;    // Tier-1 card/drawer corner radius
	float popupRadius;   // popup/dropdown/tooltip corner radius
	float keycapRadius;  // shortcut key cap corner radius
};
const Surface& SurfaceFor(Layout layout);

// Metrics, in 1080p px. Shared by both layouts.
namespace Metric {
constexpr float RowH = 30.0f;          // a control row (label, control, value)
constexpr float RowGap = 4.0f;
constexpr float LabelW = 100.0f;       // the row label column
constexpr float ValueW = 58.0f;        // the right-aligned value column
constexpr float PadX = 14.0f;          // panel inner padding, left and right
constexpr float SectionH = 32.0f;      // a section header (caption, chevron, summary)
constexpr float SegH = 26.0f;          // segmented controls, steppers, dropdowns
constexpr float TrackH = 4.0f;         // slider track
constexpr float KnobD = 14.0f;         // slider knob
constexpr float SwitchW = 32.0f;
constexpr float SwitchH = 18.0f;
constexpr float ListRowH = 46.0f;      // two-line list rows (keys, cards)
constexpr float ShortcutH = 22.0f;
constexpr float LaneH = 28.0f;         // timeline lanes
constexpr float Hairline = 1.0f;
// 4/8px spacing grid & focus metrics (gap_inter >= 2x gap_intra):
constexpr float SpaceXs = 4.0f;
constexpr float SpaceSm = 8.0f;
constexpr float SpaceMd = 12.0f;
constexpr float SpaceLg = 16.0f;
constexpr float SpaceXl = 24.0f;
constexpr float GroupGap = 16.0f;      // inter-group whitespace (>= 2x RowGap)
constexpr float SectionGap = 24.0f;
constexpr float FocusWidth = 2.0f;     // WCAG 2.4.13 focus ring thickness
constexpr float FocusOffset = 2.0f;    // outward offset from control rect
} // namespace Metric

// The type scale. Every font the UI uses is one of these roles.
enum class FontRole : uint8_t {
	Body = 0,     // 13 regular: row labels, list text
	BodyStrong,   // 13 medium: list names, control labels
	BodyBold,     // 13 bold
	Small,        // 12 regular: secondary lines, hints
	SmallStrong,  // 12 medium: buttons, segments, tabs
	Caption,      // 11 bold, drawn upper case and tracked: section and panel captions
	Tiny,         // 10 bold: key caps, chip notes
	Title,        // 18 bold: the inspector's title
	Display,      // 22 bold: the Viewfinder status card's headline
	Num,          // 13 bold, tabular figures: values
	NumSmall,     // 12 medium, tabular figures: times in lists and on the ruler
	Clock,        // 22 bold, tabular figures: the transport clocks, so a running clock never changes width
	Dial,         // 15 bold, tabular figures: the speed dial's readout
	Heading,      // 15.5 bold: card & section group headings between BodyBold (13) and Title (18)
	Count
};
// Pixel size of a role at 1080p.
float FontSize(FontRole role);

// Motion, in seconds. Tweens run off the UI clock and collapse to zero with reduced motion.
namespace Motion {
constexpr float Hover = 0.10f;
constexpr float Press = 0.06f;
constexpr float Open = 0.16f;       // a section, a popup, a drawer
constexpr float Switch = 0.14f;     // a switch's knob, a segment's highlight
constexpr float Layout = 0.22f;     // Studio <-> Viewfinder, a workspace change
} // namespace Motion

// The UI scale: client px per 1080p px. Set by the host every frame (window height / 1080 times the
// user's UI size setting, snapped so text stays sharp).
void SetScale(float scale);
float Scale();
inline float S(float px) { return px * Scale(); }
inline ImVec2 S(float x, float y) { return ImVec2(x * Scale(), y * Scale()); }

// The scale the host should use for a client area height and the user's size setting (0.75..1.5).
float ScaleFor(float clientHeight, float userSize);

} // namespace Ui
} // namespace Filmmaker
