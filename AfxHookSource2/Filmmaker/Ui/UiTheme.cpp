#include "UiTheme.h"

#include <cmath>

namespace Filmmaker {
namespace Ui {

namespace {

const Accent kAccents[kWorkspaceCount] = {
	// Camera: the editor's gold.
	{ Rgb(0xf5b041), Rgb(0xf5b041, 0x2b), Rgb(0x14110a) },
	// Config: sky blue.
	{ Rgb(0x6cb6ff), Rgb(0x6cb6ff, 0x2b), Rgb(0x0a1220) },
	// Render: the render workspace's steel grey.
	{ Rgb(0xaeb4bc), Rgb(0xaeb4bc, 0x26), Rgb(0x111316) },
};

// Studio: graphite panels docked around the viewer. The panels are frosted: the blurred, dimmed game
// frame shows faintly through them, which carries today's atmospheric backdrop into the new layout.
const Surface kStudio = {
	Rgb(0x0c0d10, 0xd8),  // canvas (over the blurred frame)
	Rgb(0x101114, 0xe6),  // bar
	Rgb(0x15171b, 0xd9),  // panel
	Rgb(0xffffff, 0x12),  // panelLine
	Rgb(0xffffff, 0x0d),  // line
	Rgb(0xffffff, 0x08),  // lineFaint
	Rgb(0x0f1114),        // field
	Rgb(0xffffff, 0x12),  // fieldLine
	Rgb(0x1c1f24),        // control
	Rgb(0xffffff, 0x1a),  // controlLine
	Rgb(0x23272d),        // controlHover
	Rgb(0x2a2e35),        // segOn
	Rgb(0xf3f4f6),        // segOnInk
	Rgb(0xa7adb7),        // segInk
	Rgb(0x22262c),        // keycap
	Rgb(0xffffff, 0x17),  // track
	0.0f,                 // panelRadius: docked panels are square
	4.0f,                 // controlRadius
	4.0f,                 // segRadius
	3.0f,                 // segInnerRadius
	28.0f,                // controlH
	0.42f,                // backdropDim
	false,                // panelShadow
};

// Viewfinder: glass cards floating over the full-screen game.
const Surface kViewfinder = {
	Rgb(0x000000, 0x00),  // canvas: none, the game is the canvas
	Rgb(0x0c0e12, 0xc7),  // bar: the command bar and pills
	Rgb(0x0c0e12, 0xd6),  // panel: glass
	Rgb(0xffffff, 0x1f),  // panelLine
	Rgb(0xffffff, 0x14),  // line
	Rgb(0xffffff, 0x0a),  // lineFaint
	Rgb(0xffffff, 0x0f),  // field
	Rgb(0xffffff, 0x17),  // fieldLine
	Rgb(0xffffff, 0x0d),  // control
	Rgb(0xffffff, 0x26),  // controlLine
	Rgb(0xffffff, 0x1a),  // controlHover
	Rgb(0xeef1f4),        // segOn
	Rgb(0x0c0e12),        // segOnInk
	Rgb(0xb9c0c9),        // segInk
	Rgb(0xffffff, 0x14),  // keycap
	Rgb(0xffffff, 0x1f),  // track
	10.0f,                // panelRadius
	6.0f,                 // controlRadius
	13.0f,                // segRadius
	11.0f,                // segInnerRadius
	30.0f,                // controlH
	0.55f,                // backdropDim
	true,                 // panelShadow
};

const float kFontSizes[(int)FontRole::Count] = {
	13.0f,  // Body
	13.0f,  // BodyStrong
	13.0f,  // BodyBold
	12.0f,  // Small
	12.0f,  // SmallStrong
	11.0f,  // Caption
	10.0f,  // Tiny
	18.0f,  // Title
	22.0f,  // Display
	13.0f,  // Num
	12.0f,  // NumSmall
	22.0f,  // Clock
	15.0f,  // Dial
};

float g_scale = 1.0f;

} // namespace

const Accent& AccentFor(Workspace workspace) {
	const int i = (int)workspace;
	return kAccents[(i >= 0 && i < kWorkspaceCount) ? i : 0];
}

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
	// window drag does not rebuild the font atlas for every pixel.
	float s = clientHeight / 1080.0f;
	if (s < 0.6667f) s = 0.6667f;
	s *= userSize;
	return std::round(s * 16.0f) / 16.0f;
}

} // namespace Ui
} // namespace Filmmaker
