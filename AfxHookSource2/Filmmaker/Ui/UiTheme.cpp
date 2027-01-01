#include "UiTheme.h"

#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

const Accent kPrimaryAccent = { Rgb(0xf5b041), Rgb(0xf5b041, 0x2b), Rgb(0x14110a) };

const Accent kAccents[kWorkspaceCount] = {
	// Camera: the editor's gold.
	{ Rgb(0xf5b041), Rgb(0xf5b041, 0x2b), Rgb(0x14110a) },
	// Config: sky blue.
	{ Rgb(0x6cb6ff), Rgb(0x6cb6ff, 0x2b), Rgb(0x0a1220) },
	// Render: cool slate-steel workspace identity (Primary CTAs use PrimaryAccent() Gold for pop-out).
	{ Rgb(0x9cb0c9), Rgb(0x9cb0c9, 0x26), Rgb(0x10141a) },
};

// Studio: halation-free cool-slate panels docked around the viewer (OKLCH H ~ 258 deg,
// L: 0.180 canvas -> 0.200 bar -> 0.225 panel -> 0.255 card -> 0.275 popup/control).
const Surface kStudio = {
	Rgb(0x101318, 0xe0),  // canvas (over the blurred frame)
	Rgb(0x14181e, 0xee),  // bar
	Rgb(0x191d24, 0xe6),  // panel
	Wash(0x1a),           // panelLine
	Wash(0x12),           // line
	Wash(0x0a),           // lineFaint
	Rgb(0x111419),        // field (sunken well)
	Wash(0x33),           // fieldLine (crisp WCAG 1.4.11 boundary)
	Rgb(0x232832),        // control
	Wash(0x3d),           // controlLine
	Rgb(0x2b313e),        // controlHover
	Rgb(0x2e3440),        // segOn
	Ink::Strong,          // segOnInk
	Ink::Muted,           // segInk
	Rgb(0x252b35),        // keycap
	Wash(0x30),           // track
	0.0f,                 // panelRadius: docked panels are square
	4.0f,                 // controlRadius
	5.0f,                 // segRadius (concentric: 5 - 2 = 3)
	3.0f,                 // segInnerRadius
	28.0f,                // controlH
	0.42f,                // backdropDim
	false,                // panelShadow
	Rgb(0x111419),        // well
	Rgb(0x1f242d),        // card
	Rgb(0x262c37),        // cardHover
	Rgb(0x232833, 0xf7),  // popup
	Wash(0x1c),           // topRim
	Ink::FocusRing,       // focusRing
	6.0f,                 // cardRadius
	8.0f,                 // popupRadius (concentric: 8 - 4 = 4 inner row)
	3.0f,                 // keycapRadius
};

// Viewfinder: dark cool-slate glass cards floating over the full-screen game with tightened
// biome-contrast stability and calm elevated active segments (no glaring pure-white pills).
const Surface kViewfinder = {
	Rgb(0x000000, 0x00),  // canvas: none, the game is the canvas
	Rgb(0x11151c, 0xd9),  // bar: the command bar and pills
	Rgb(0x13171e, 0xe4),  // panel: glass
	Wash(0x26),           // panelLine
	Wash(0x18),           // line
	Wash(0x0d),           // lineFaint
	Rgb(0x0e1117, 0xd0),  // field (sunken well, darker than control)
	Wash(0x36),           // fieldLine
	Rgb(0x242a35, 0xd8),  // control
	Wash(0x42),           // controlLine
	Rgb(0x2d3442, 0xe6),  // controlHover
	Rgb(0x2d3442),        // segOn (calm elevated slate, kills white glare)
	Ink::Strong,          // segOnInk
	Ink::Muted,           // segInk
	Rgb(0x222833, 0xe0),  // keycap
	Wash(0x36),           // track
	12.0f,                // panelRadius (concentric with 4px dock pad -> 8px card)
	6.0f,                 // controlRadius
	13.0f,                // segRadius (concentric: 13 - 2 = 11)
	11.0f,                // segInnerRadius
	30.0f,                // controlH
	0.40f,                // backdropDim (reduces bright-map washout)
	true,                 // panelShadow
	Rgb(0x0e1117, 0xd0),  // well
	Rgb(0x1c212b, 0xd8),  // card
	Rgb(0x242a36, 0xe0),  // cardHover
	Rgb(0x1e232e, 0xf7),  // popup
	Wash(0x24),           // topRim
	Ink::FocusRing,       // focusRing
	8.0f,                 // cardRadius
	10.0f,                // popupRadius (concentric: 10 - 4 = 6 inner row)
	3.0f,                 // keycapRadius
};

const float kFontSizes[(int)FontRole::Count] = {
	13.0f,  // Body
	13.0f,  // BodyStrong
	13.0f,  // BodyBold
	12.0f,  // Small
	12.0f,  // SmallStrong
	11.5f,  // Caption
	11.0f,  // Tiny
	18.0f,  // Title
	22.0f,  // Display
	13.0f,  // Num
	12.0f,  // NumSmall
	22.0f,  // Clock
	15.0f,  // Dial
	15.5f,  // Heading
};

float g_scale = 1.0f;

} // namespace

const Accent& AccentFor(Workspace workspace) {
	const int i = (int)workspace;
	return kAccents[(i >= 0 && i < kWorkspaceCount) ? i : 0];
}

const Accent& PrimaryAccent() { return kPrimaryAccent; }

const Surface& SurfaceFor(Layout layout) {
	return layout == Layout::Viewfinder ? kViewfinder : kStudio;
}

float FontSize(FontRole role) {
	const int i = (int)role;
	return (i >= 0 && i < (int)FontRole::Count) ? kFontSizes[i] : 13.0f;
}

void SetScale(float scale) { g_scale = (scale > 0.25f && scale < 8.0f) ? scale : 1.0f; }
float Scale() { return g_scale; }

float ScaleFor(float clientHeight, float userSize) {
	if (!(clientHeight > 0.0f)) return 1.0f;
	if (!(userSize >= 0.75f && userSize <= 1.5f)) userSize = 1.0f;
	// Below 720p the panels would not fit; above, text keeps its 1080p proportion. Snap to 1/16 so a
	// window drag does not rebuild the font atlas for every pixel, and hold a readability floor of
	// 0.75 at >=600px height so small roles never collapse to 5-7px.
	float s = clientHeight / 1080.0f;
	if (s < 0.6667f) s = 0.6667f;
	s *= userSize;
	if (clientHeight >= 600.0f && s < 0.75f) s = 0.75f;
	return std::round(s * 16.0f) / 16.0f;
}

} // namespace Ui
} // namespace Filmmaker
