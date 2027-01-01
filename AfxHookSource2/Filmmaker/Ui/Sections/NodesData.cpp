// Config › Nodes: the type, preset and parameter tables (see NodesData.h). Ported row for row from
// ConfigHudNodesTabJs.h; the English text is the key of the localization tables, so every existing
// translation carries over.

#include "NodesData.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace Filmmaker {
namespace Ui {
namespace NodesData {

const char* CatName(Cat c) {
	switch (c) {
	case Cat::Masks: return TX("Masks");
	case Cat::Color: return TX("Color");
	case Cat::Light: return TX("Light and lens");
	case Cat::Blur: return TX("Blur and sharpen");
	case Cat::Distort: return TX("Distort and frame");
	case Cat::Stylize: return TX("Stylize");
	case Cat::Time: return TX("Time");
	case Cat::Damage: return TX("Film and damage");
	default: return TX("Devices");
	}
}

namespace {

std::string Lower(const char* s) {
	std::string out = s ? s : "";
	for (char& ch : out) ch = (char)std::tolower((unsigned char)ch);
	return out;
}

} // namespace

// ---------------------------------------------------------------------------------------------- types

const std::vector<TypeInfo>& Types() {
	static const std::vector<TypeInfo> all = [] {
		using C = Cat;
		std::vector<TypeInfo> v = {
			{ "depth_range", TX("Depth Range"), true, "depth distance near far z", C::Masks },
			{ "sky_mask", TX("Sky Mask"), true, "sky skybox horizon", C::Masks },
			{ "player_matte", TX("Player Matte"), true, "player subject person character", C::Masks },
			{ "fog_mask", TX("Fog Mask"), true, "fog haze atmosphere", C::Masks },
			{ "luma_key", TX("Luma Key"), true, "luma brightness highlights shadows key", C::Masks },
			{ "mask_combine", TX("Mask Combine"), true, "combine merge union intersect subtract invert", C::Masks },
			{ "mask_feather", TX("Mask Feather"), true, "feather blur soften grow shrink expand choke", C::Masks },
			{ "height_mask", TX("Height Mask"), true, "height altitude water ground floor level z", C::Masks },
			{ "hue_key", TX("Hue Key"), true, "hue color colour key chroma select", C::Masks },
			{ "radial_mask", TX("Radial Mask"), true, "radial circle ellipse spot center shape", C::Masks },
			{ "box_mask", TX("Box Mask"), true, "box rectangle square shape window letterbox", C::Masks },
			{ "gradient_mask", TX("Gradient Mask"), true, "gradient ramp linear graduated top bottom", C::Masks },
			{ "edge_mask", TX("Edge Mask"), true, "edge silhouette contour depth lines", C::Masks },
			{ "noise_mask", TX("Noise Mask"), true, "noise clouds random flicker smoke animated", C::Masks },
			{ "player_radius", TX("Around Player"), true, "around player sphere radius near proximity focus", C::Masks },
			{ "color_key", TX("Color Key"), true, "color colour key chroma green screen select pick", C::Masks },
			{ "normal_mask", TX("Surface Mask"), true, "surface normal floor ground wall ceiling facing snow", C::Masks },
			{ "mask_edge", TX("Mask Edge"), true, "mask edge border rim outline ring", C::Masks },
			{ "grade", TX("Color Grade"), false, "grade color colour saturation contrast exposure temperature", C::Color },
			{ "glow", TX("Glow"), false, "glow bloom light", C::Light },
			{ "outline", TX("Outline"), false, "outline edge stroke", C::Stylize },
			{ "distortion", TX("Distortion"), false, "distortion distort ripple heat haze chromatic warp", C::Distort },
			{ "lift_gamma_gain", TX("Lift Gamma Gain"), false, "lift gamma gain wheels shadows midtones highlights resolve", C::Color },
			{ "hue_shift", TX("Hue Shift"), false, "hue shift rotate vibrance saturation colour color", C::Color },
			{ "duotone", TX("Duotone"), false, "duotone gradient map two tone tint", C::Color },
			{ "color_fill", TX("Color Fill"), false, "color colour fill tint overlay multiply screen solid", C::Color },
			{ "blur", TX("Blur"), false, "blur soft defocus smooth", C::Blur },
			{ "depth_blur", TX("Depth Blur"), false, "depth blur focus dof bokeh lens", C::Blur },
			{ "sharpen", TX("Sharpen"), false, "sharpen crisp detail unsharp", C::Blur },
			{ "vignette", TX("Vignette"), false, "vignette corners dark edges frame", C::Light },
			{ "film_grain", TX("Film Grain"), false, "film grain noise texture analog", C::Damage },
			{ "light_rays", TX("Light Rays"), false, "light rays god rays sun shafts volumetric", C::Light },
			{ "depth_fog", TX("Depth Fog"), false, "depth fog haze mist atmosphere distance", C::Light },
			{ "posterize", TX("Posterize"), false, "posterize bands levels cel toon", C::Stylize },
			{ "pixelate", TX("Pixelate"), false, "pixelate mosaic censor blocks retro", C::Stylize },
			{ "halftone", TX("Halftone"), false, "halftone dots comic print", C::Stylize },
			{ "ink_lines", TX("Ink Lines"), false, "ink lines sketch toon edges comic drawing", C::Stylize },
			{ "scanlines", TX("Scanlines"), false, "scanlines crt tv retro monitor vhs", C::Damage },
			{ "glitch", TX("Glitch"), false, "glitch datamosh digital rgb split error", C::Damage },
			{ "thermal", TX("Thermal"), false, "thermal heat infrared predator false color", C::Device },
			{ "night_vision", TX("Night Vision"), false, "night vision nvg green goggles", C::Device },
			{ "invert", TX("Invert"), false, "invert negative", C::Color },
			{ "tonemap", TX("Tonemap"), false, "tonemap filmic aces exposure contrast curve", C::Color },
			{ "split_tone", TX("Split Tone"), false, "split tone teal orange shadows highlights tint grade", C::Color },
			{ "glare", TX("Glare"), false, "glare streaks star anamorphic flare ghosts fog glow bloom", C::Light },
			{ "halation", TX("Halation"), false, "halation film red glow highlights bleed", C::Light },
			{ "lens_distortion", TX("Lens Distortion"), false, "lens distortion barrel pincushion fisheye dispersion", C::Light },
			{ "chromatic_aberration", TX("Chromatic Aberration"), false, "chromatic aberration fringe rgb lens", C::Light },
			{ "directional_blur", TX("Directional Blur"), false, "directional motion blur streak speed", C::Blur },
			{ "radial_blur", TX("Radial Blur"), false, "radial zoom spin blur speed", C::Blur },
			{ "tilt_shift", TX("Tilt Shift"), false, "tilt shift miniature blur band", C::Blur },
			{ "refraction", TX("Refraction"), false, "refraction glass water heat distort cloak predator", C::Distort },
			{ "kuwahara", TX("Kuwahara"), false, "kuwahara paint painterly oil watercolor", C::Stylize },
			{ "cel_shade", TX("Cel Shade"), false, "cel shade toon comic borderlands outline hatching ink", C::Stylize },
			{ "mirror", TX("Mirror"), false, "mirror kaleidoscope symmetry flip", C::Distort },
			{ "film_damage", TX("Film Damage"), false, "film damage scratches dust flicker old weave", C::Damage },
			{ "analog_damage", TX("Analog Damage"), false, "analog damage vhs tape tracking retro", C::Damage },
			{ "silhouette", TX("Silhouette"), false, "silhouette solid color colour flat fill players shadow", C::Stylize },
			{ "letterbox", TX("Letterbox"), false, "letterbox bars cinema widescreen aspect pillarbox", C::Distort },
			{ "camera_shake", TX("Camera Shake"), false, "camera shake handheld jitter wobble", C::Distort },
			{ "warp", TX("Warp"), false, "warp ripple swirl vortex wave bulge pinch twirl", C::Distort },
			{ "transform", TX("Transform"), false, "transform zoom rotate move offset punch in scale", C::Distort },
			{ "echo_trails", TX("Echo Trails"), false, "echo trails ghost afterimage motion smear time", C::Time },
			{ "stop_motion", TX("Stop Motion"), false, "stop motion choppy frame rate hold stutter time", C::Time },
			{ "color_ramp", TX("Color Ramp"), false, "color colour ramp gradient map palette fire ice", C::Color },
			{ "bokeh_blur", TX("Bokeh Blur"), false, "bokeh lens blur aperture defocus discs", C::Blur },
			{ "filter", TX("Filter"), false, "filter soften sharpen laplace sobel prewitt kirsch emboss edges", C::Blur },
			{ "contrast_pop", TX("Contrast Pop"), false, "contrast pop clarity local detail texture punch", C::Color },
			{ "jpeg_damage", TX("JPEG Damage"), false, "jpeg compression blocks artifacts datamosh damage", C::Damage },
			{ "watercolor", TX("Watercolor"), false, "watercolor watercolour paint painting wash paper", C::Stylize },
			{ "pencil_sketch", TX("Pencil Sketch"), false, "pencil sketch drawing graphite hatching paper", C::Stylize },
			{ "lens_flare", TX("Lens Flare"), false, "lens flare sun ghosts streak halo", C::Light },
			{ "drop_shadow", TX("Drop Shadow"), false, "drop shadow cast offset outline", C::Stylize },
			{ "prism", TX("Prism"), false, "prism spectrum rainbow dispersion split", C::Light },
		};
		std::stable_sort(v.begin(), v.end(), [](const TypeInfo& a, const TypeInfo& b) { return (int)a.cat < (int)b.cat; });
		return v;
	}();
	return all;
}

bool TypeMatches(const TypeInfo& type, const char* query) {
	if (!query || !*query) return true;
	const std::string q = Lower(query);
	return Lower(T(type.name)).find(q) != std::string::npos || Lower(type.keys).find(q) != std::string::npos
		|| Lower(type.token).find(q) != std::string::npos;
}

const std::vector<Preset>& Presets() {
	static const std::vector<Preset> all = {
		{ "color_subject_desat_world", TX("Color subject, desaturate world") },
		{ "glow_through_fog", TX("Glow through the fog") },
		{ "player_neon_outline", TX("Player neon outline") },
		{ "sky_grade_heat_haze", TX("Sky grade & heat haze") },
		{ "depth_spotlight", TX("Depth spotlight") },
		{ "solid_color_players", TX("Solid color players") },
		{ "neon_silhouettes", TX("Neon silhouettes") },
		{ "shimmering_players", TX("Shimmering players") },
		{ "ghost_trails", TX("Ghost trails") },
		{ "sin_city", TX("Sin City") },
		{ "comic_cel_shade", TX("Comic cel shade") },
		{ "comic_book", TX("Comic book") },
		{ "teal_orange", TX("Teal and orange") },
		{ "anamorphic", TX("Anamorphic") },
		{ "dreamy_glow", TX("Dreamy glow") },
		{ "miniature", TX("Miniature") },
		{ "old_film", TX("Old film") },
		{ "vhs_tape", TX("VHS tape") },
		{ "painting", TX("Painting") },
		{ "pencil_drawing", TX("Pencil drawing") },
		{ "night_vision_goggles", TX("Night-vision goggles") },
		{ "thermal_scope", TX("Thermal scope") },
	};
	return all;
}

// ---------------------------------------------------------------------------------------------- ports

bool IsMaskProcessor(const std::string& type) { return type == "mask_combine" || type == "mask_feather" || type == "mask_edge"; }

int LinkPort(const NodesModel::Node& from, const TypeInfo& added) {
	if (IsMaskProcessor(added.token)) return from.mask ? 0 : -1;
	if (added.mask) return -1;
	return from.mask ? 1 : 0;
}

int Inputs(const NodesModel::Node& n, int out[2]) {
	if (n.Output() || n.type == "mask_feather" || n.type == "mask_edge") { out[0] = 0; return 1; }
	if (n.type == "mask_combine") { out[0] = 0; out[1] = 1; return 2; }
	if (n.mask) return 0;
	out[0] = 0;
	out[1] = 1;
	return 2;
}

const char* PortLabel(const NodesModel::Node& n, int port) {
	if (n.type == "mask_combine") return port == 0 ? TX("Mask A") : TX("Mask B");
	if (n.type == "mask_feather" || n.type == "mask_edge") return TX("Mask");
	return port == 0 ? TX("Image") : TX("Mask");
}

bool PortIsMask(const NodesModel::Node& n, int port) { return IsMaskProcessor(n.type) || (!n.Output() && port == 1); }

// ---------------------------------------------------------------------------------------------- schemas

#define DEG "\xC2\xB0"
#define PN(idx, label, mn, mx, dec, unit) { idx, label, mn, mx, dec, unit, false }
#define PB(idx, label) { idx, label, 0.0f, 1.0f, 0, "", true }

namespace {

struct Schema {
	const char* type;
	std::vector<ParamDef> rows;
};

const std::vector<Schema>& Schemas() {
	static const std::vector<Schema> all = {
		{ "depth_range", { PN(0, "Near", 0, 4000, 0, "u"), PN(1, "Far", 50, 8000, 0, "u"), PN(2, "Softness", 1, 1000, 0, "u"), PB(3, "Invert mask") } },
		{ "sky_mask", { PN(0, "Sky cutoff", 2000, 28000, 0, "u"), PN(1, "Softness", 10, 4000, 0, "u"), PB(2, "Invert mask") } },
		{ "player_matte", { PB(0, "Picked player only"), PB(2, "Invert (select world)"), PB(3, "See through smoke"), PB(4, "First-person arms") } },
		{ "fog_mask", { PN(0, "Fog start", 0, 3000, 0, "u"), PN(1, "Fog end", 100, 8000, 0, "u"), PN(2, "Density", 0.1, 4, 2, "x"), PB(3, "Invert mask") } },
		{ "luma_key", { PN(0, "Threshold", 0, 1, 2, ""), PN(1, "Softness", 0.01, 0.5, 2, ""), PB(2, "Invert mask") } },
		{ "mask_combine", { PN(0, "Op (0 Union, 1 Intersect, 2 Sub, 3 Inv)", 0, 3, 0, "") } },
		{ "grade", { PN(0, "Saturation", 0, 2.5, 2, "x"), PN(1, "Contrast", 0.2, 2.5, 2, "x"), PN(2, "Exposure", -2, 2, 2, "EV"), PN(3, "Temperature", -1, 1, 2, ""), PN(7, "Mix", 0, 1, 2, "") } },
		{ "glow", { PN(0, "Threshold", 0, 1, 2, ""), PN(1, "Intensity", 0, 4, 2, "x"), PN(2, "Radius", 2, 36, 0, "px"), PN(6, "Mix", 0, 1, 2, "") } },
		{ "outline", { PN(0, "Thickness", 1, 10, 1, "px"), PN(1, "Edge threshold", 0.05, 0.8, 2, ""), PN(5, "Opacity", 0, 1, 2, "") } },
		{ "distortion", { PN(0, "Mode (0 Rip, 1 Haze, 2 Rad, 3 Chr)", 0, 3, 0, ""), PN(1, "Strength", 0, 2, 2, ""), PN(2, "Scale", 2, 40, 0, ""), PN(3, "Speed", 0, 10, 1, ""), PN(4, "Chromatic", 0, 2, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "output", { PN(0, "Master mix", 0, 1, 2, "") } },
		{ "height_mask", { PN(0, "Min height", -2000, 4000, 0, "u"), PN(1, "Max height", -2000, 4000, 0, "u"), PN(2, "Softness", 1, 500, 0, "u"), PB(3, "Invert mask") } },
		{ "hue_key", { PN(0, "Hue", 0, 360, 0, DEG), PN(1, "Hue range", 1, 180, 0, DEG), PN(2, "Softness", 0, 90, 0, DEG), PN(3, "Min saturation", 0, 1, 2, ""), PB(4, "Invert mask") } },
		{ "radial_mask", { PN(0, "Center X", 0, 1, 2, ""), PN(1, "Center Y", 0, 1, 2, ""), PN(2, "Radius", 0, 1.5, 2, ""), PN(3, "Softness", 0, 1, 2, ""), PN(4, "Aspect", 0.2, 4, 2, "x"), PB(5, "Invert mask") } },
		{ "gradient_mask", { PN(0, "Angle", 0, 360, 0, DEG), PN(1, "Position", 0, 1, 2, ""), PN(2, "Softness", 0, 1, 2, ""), PB(3, "Invert mask") } },
		{ "edge_mask", { PN(0, "Threshold", 0.005, 0.5, 3, ""), PN(1, "Thickness", 0.5, 6, 1, "px"), PB(2, "Invert mask") } },
		{ "noise_mask", { PN(0, "Scale", 0.5, 40, 1, ""), PN(1, "Speed", 0, 5, 2, ""), PN(2, "Threshold", 0, 1, 2, ""), PN(3, "Softness", 0, 1, 2, ""), PB(4, "Invert mask") } },
		{ "player_radius", { PN(0, "Radius", 10, 3000, 0, "u"), PN(1, "Softness", 1, 2000, 0, "u"), PB(2, "Invert mask") } },
		{ "mask_feather", { PN(0, "Radius", 0, 40, 1, "px"), PN(1, "Grow", -1, 1, 2, ""), PB(2, "Invert mask") } },
		{ "blur", { PN(0, "Radius", 0, 40, 1, "px"), PN(1, "Mix", 0, 1, 2, "") } },
		{ "sharpen", { PN(0, "Amount", 0, 3, 2, ""), PN(1, "Radius", 0.5, 6, 1, "px"), PN(2, "Mix", 0, 1, 2, "") } },
		{ "vignette", { PN(0, "Strength", 0, 1, 2, ""), PN(1, "Radius", 0, 1.5, 2, ""), PN(2, "Softness", 0, 1.5, 2, ""), PN(3, "Red", 0, 1, 2, ""), PN(4, "Green", 0, 1, 2, ""), PN(5, "Blue", 0, 1, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "film_grain", { PN(0, "Amount", 0, 0.5, 2, ""), PN(1, "Size", 0.5, 6, 1, "px"), PN(2, "Color", 0, 1, 2, ""), PN(3, "Mix", 0, 1, 2, "") } },
		{ "posterize", { PN(0, "Levels", 2, 16, 0, ""), PN(1, "Mix", 0, 1, 2, "") } },
		{ "pixelate", { PN(0, "Size", 1, 64, 0, "px"), PN(1, "Mix", 0, 1, 2, "") } },
		{ "duotone", { PN(0, "Shadow red", 0, 1, 2, ""), PN(1, "Shadow green", 0, 1, 2, ""), PN(2, "Shadow blue", 0, 1, 2, ""), PN(3, "Highlight red", 0, 1, 2, ""), PN(4, "Highlight green", 0, 1, 2, ""), PN(5, "Highlight blue", 0, 1, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "lift_gamma_gain", { PN(0, "Lift", -0.5, 0.5, 2, ""), PN(1, "Gamma", 0.2, 3, 2, ""), PN(2, "Gain", 0, 3, 2, ""), PN(3, "Saturation", 0, 2.5, 2, "x"), PN(4, "Mix", 0, 1, 2, "") } },
		{ "hue_shift", { PN(0, "Hue", -180, 180, 0, DEG), PN(1, "Saturation", 0, 2.5, 2, "x"), PN(2, "Vibrance", -1, 1, 2, ""), PN(3, "Mix", 0, 1, 2, "") } },
		{ "depth_fog", { PN(0, "Fog start", 0, 5000, 0, "u"), PN(1, "Fog end", 50, 20000, 0, "u"), PN(2, "Density", 0.1, 4, 2, "x"), PN(3, "Red", 0, 1, 2, ""), PN(4, "Green", 0, 1, 2, ""), PN(5, "Blue", 0, 1, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "light_rays", { PN(0, "Threshold", 0, 1, 2, ""), PN(1, "Strength", 0, 3, 2, ""), PN(2, "Length", 0, 1, 2, ""), PN(3, "Center X", 0, 1, 2, ""), PN(4, "Center Y", 0, 1, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "scanlines", { PN(0, "Lines", 60, 1200, 0, ""), PN(1, "Strength", 0, 1, 2, ""), PN(2, "Curvature", 0, 1, 2, ""), PN(3, "Speed", 0, 10, 1, ""), PN(4, "Mix", 0, 1, 2, "") } },
		{ "glitch", { PN(0, "Strength", 0, 1, 2, ""), PN(1, "Size", 4, 120, 0, "px"), PN(2, "Speed", 0.1, 30, 1, ""), PN(3, "RGB split", 0, 2, 2, ""), PN(4, "Mix", 0, 1, 2, "") } },
		{ "thermal", { PN(0, "Palette (0 White hot, 1 Black hot, 2 Ironbow, 3 Sepia)", 0, 3, 0, ""), PN(1, "Contrast", 0.2, 3, 2, "x"), PN(2, "People heat", 0, 1, 2, ""), PN(3, "Noise", 0, 1, 2, ""), PN(4, "Blur", 0, 6, 1, "px"),
			PN(5, "Scope (0 Off, 1 Circle, 2 Reticle)", 0, 2, 0, ""), PN(6, "Sway", 0, 2, 2, ""), PN(7, "Mix", 0, 1, 2, "") } },
		{ "night_vision", { PN(0, "Gain", 0.5, 12, 2, "x"), PN(1, "Scintillation", 0, 1, 2, ""), PN(2, "Halo", 0, 2, 2, ""),
			PN(3, "Tube (0 Full frame, 1 One tube, 2 Two tubes)", 0, 2, 0, ""), PB(4, "White phosphor"), PN(5, "Sway", 0, 2, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "ink_lines", { PN(0, "Threshold", 0.01, 0.6, 2, ""), PN(1, "Strength", 0, 2, 2, ""), PN(2, "Paper", 0, 1, 2, ""), PN(3, "Mix", 0, 1, 2, "") } },
		{ "invert", { PN(0, "Mix", 0, 1, 2, "") } },
		{ "halftone", { PN(0, "Size", 2, 40, 0, "px"), PN(1, "Angle", 0, 90, 0, DEG), PN(2, "Mix", 0, 1, 2, "") } },
		{ "depth_blur", { PN(0, "Focus distance", 10, 5000, 0, "u"), PN(1, "Focus range", 10, 3000, 0, "u"), PN(2, "Radius", 0, 24, 1, "px"), PN(3, "Mix", 0, 1, 2, "") } },
		{ "box_mask", { PN(0, "Center X", 0, 1, 2, ""), PN(1, "Center Y", 0, 1, 2, ""), PN(2, "Width", 0, 1.5, 2, ""), PN(3, "Height", 0, 1.5, 2, ""), PN(4, "Angle", -180, 180, 0, DEG), PN(5, "Softness", 0, 0.5, 3, ""), PB(6, "Invert mask") } },
		{ "lens_distortion", { PN(0, "Distortion", -1, 1, 2, ""), PN(1, "Dispersion", 0, 0.3, 3, ""), PB(2, "Fit to frame"), PN(3, "Mix", 0, 1, 2, "") } },
		{ "directional_blur", { PN(0, "Angle", 0, 360, 0, DEG), PN(1, "Length", 0, 200, 0, "px"), PN(2, "Mix", 0, 1, 2, "") } },
		{ "radial_blur", { PN(0, "Center X", 0, 1, 2, ""), PN(1, "Center Y", 0, 1, 2, ""), PN(2, "Amount", 0, 1, 2, ""), PB(3, "Spin"), PN(4, "Mix", 0, 1, 2, "") } },
		{ "glare", { PN(0, "Type (0 Streaks, 1 Star 4, 2 Star 6, 3 Ghosts, 4 Fog glow)", 0, 4, 0, ""), PN(1, "Threshold", 0, 1, 2, ""), PN(2, "Length", 0, 0.6, 2, ""), PN(3, "Intensity", 0, 4, 2, "x"), PN(4, "Warmth", -1, 1, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "halation", { PN(0, "Threshold", 0, 1, 2, ""), PN(1, "Radius", 2, 60, 0, "px"), PN(2, "Intensity", 0, 3, 2, "x"), PN(3, "Red", 0, 1, 2, ""), PN(4, "Green", 0, 1, 2, ""), PN(5, "Blue", 0, 1, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "chromatic_aberration", { PN(0, "Amount", 0, 30, 1, "px"), PB(1, "Lateral"), PB(2, "Clear centre"), PN(3, "Mix", 0, 1, 2, "") } },
		{ "kuwahara", { PN(0, "Radius", 1, 12, 1, "px"), PN(1, "Mix", 0, 1, 2, "") } },
		{ "cel_shade", { PN(0, "Bands", 2, 8, 0, ""), PN(1, "Outline", 0.5, 6, 1, "px"), PN(2, "Outline strength", 0, 1, 2, ""), PN(3, "Depth edges", 0.005, 0.3, 3, ""), PN(4, "Crease edges", 0.05, 1, 2, ""), PN(5, "Hatching", 0, 1, 2, ""), PN(6, "Saturation", 0, 2.5, 2, "x"), PN(7, "Mix", 0, 1, 2, "") } },
		{ "refraction", { PN(0, "Strength", 0, 3, 2, ""), PN(1, "Scale", 0.5, 40, 1, ""), PN(2, "Speed", 0, 5, 2, ""), PN(3, "Chromatic", 0, 2, 2, ""), PB(4, "Bend at mask edges"), PN(5, "Mix", 0, 1, 2, "") } },
		{ "film_damage", { PN(0, "Scratches", 0, 1, 2, ""), PN(1, "Dust", 0, 1, 2, ""), PN(2, "Flicker", 0, 1, 2, ""), PN(3, "Gate weave", 0, 1, 2, ""), PN(4, "Age", 0, 1, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "tilt_shift", { PN(0, "Focus", 0, 1, 2, ""), PN(1, "Band", 0, 1, 2, ""), PN(2, "Blur", 0, 30, 1, "px"), PN(3, "Saturation", 0, 2.5, 2, "x"), PN(4, "Mix", 0, 1, 2, "") } },
		{ "tonemap", { PN(0, "Exposure", -3, 3, 2, "EV"), PN(1, "Contrast", 0.2, 2.5, 2, "x"), PN(2, "Curve (0 Filmic, 1 Soft, 2 Punchy)", 0, 2, 0, ""), PN(3, "Mix", 0, 1, 2, "") } },
		{ "split_tone", { PN(0, "Shadow hue", 0, 360, 0, DEG), PN(1, "Shadow amount", 0, 1, 2, ""), PN(2, "Highlight hue", 0, 360, 0, DEG), PN(3, "Highlight amount", 0, 1, 2, ""), PN(4, "Balance", -1, 1, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "mirror", { PN(0, "Mode (0 Left to right, 1 Top to bottom, 2 Kaleidoscope)", 0, 2, 0, ""), PN(1, "Segments", 2, 16, 0, ""), PN(2, "Angle", 0, 360, 0, DEG), PN(3, "Mix", 0, 1, 2, "") } },
		{ "analog_damage", { PN(0, "Tracking", 0, 1, 2, ""), PN(1, "Noise", 0, 1, 2, ""), PN(2, "Color bleed", 0, 2, 2, ""), PN(3, "Wobble", 0, 2, 2, ""), PN(4, "Mix", 0, 1, 2, "") } },
		{ "color_key", { PN(0, "Red", 0, 1, 2, ""), PN(1, "Green", 0, 1, 2, ""), PN(2, "Blue", 0, 1, 2, ""), PN(3, "Tolerance", 0, 1, 2, ""), PN(4, "Softness", 0, 0.5, 2, ""), PB(5, "Invert mask") } },
		{ "normal_mask", { PN(0, "Facing (0 Floors, 1 Ceilings, 2 Walls, 3 Toward camera, 4 Edge-on)", 0, 4, 0, ""), PN(1, "Tolerance", 0, 1, 2, ""), PN(2, "Softness", 0, 1, 2, ""), PB(3, "Invert mask") } },
		{ "mask_edge", { PN(0, "Width", 0.5, 30, 1, "px"), PN(1, "Softness", 0, 1, 2, ""), PN(2, "Side (0 Both, 1 Inside, 2 Outside)", 0, 2, 0, ""), PB(3, "Invert mask") } },
		{ "silhouette", { PN(0, "Red", 0, 1, 2, ""), PN(1, "Green", 0, 1, 2, ""), PN(2, "Blue", 0, 1, 2, ""), PN(3, "Detail", 0, 1, 2, ""), PN(4, "Rim", 0, 12, 1, "px"), PN(5, "Rim strength", 0, 2, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "letterbox", { PN(0, "Aspect ratio", 1, 3, 2, ":1"), PN(1, "Softness", 0, 40, 0, "px"), PN(2, "Offset", -1, 1, 2, ""), PN(3, "Red", 0, 1, 2, ""), PN(4, "Green", 0, 1, 2, ""), PN(5, "Blue", 0, 1, 2, ""), PN(6, "Mix", 0, 1, 2, "") } },
		{ "camera_shake", { PN(0, "Amount", 0, 60, 1, "px"), PN(1, "Rotation", 0, 5, 2, DEG), PN(2, "Speed", 0, 6, 2, ""), PB(3, "Zoom to hide edges"), PN(4, "Motion blur", 0, 2, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "warp", { PN(0, "Mode (0 Ripple, 1 Swirl, 2 Wave, 3 Bulge, 4 Pinch)", 0, 4, 0, ""), PN(1, "Strength", -2, 2, 2, ""), PN(2, "Radius", 0.02, 1.5, 2, ""), PN(3, "Center X", 0, 1, 2, ""), PN(4, "Center Y", 0, 1, 2, ""), PN(5, "Frequency", 1, 40, 1, ""), PN(6, "Speed", 0, 5, 2, ""), PN(7, "Mix", 0, 1, 2, "") } },
		{ "transform", { PN(0, "Zoom", 0.2, 4, 2, "x"), PN(1, "Angle", -180, 180, 1, DEG), PN(2, "Offset X", -1, 1, 3, ""), PN(3, "Offset Y", -1, 1, 3, ""), PN(4, "Edges (0 Stretch, 1 Mirror, 2 Black)", 0, 2, 0, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "echo_trails", { PN(0, "Persistence", 0, 0.99, 2, ""), PN(1, "Blend (0 Lighten, 1 Add, 2 Smear)", 0, 2, 0, ""), PN(2, "Mix", 0, 1, 2, "") } },
		{ "stop_motion", { PN(0, "Frames per second", 1, 30, 0, ""), PN(1, "Mix", 0, 1, 2, "") } },
		{ "color_ramp", { PN(0, "Palette (0 Fire, 1 Ice, 2 Sunset, 3 Toxic, 4 Vaporwave, 5 Gold, 6 Blood, 7 Ocean, 8 Rainbow)", 0, 8, 0, ""), PN(1, "Offset", -1, 1, 2, ""), PN(2, "Contrast", 0.2, 3, 2, "x"), PB(3, "Reverse"), PN(4, "Mix", 0, 1, 2, "") } },
		{ "bokeh_blur", { PN(0, "Radius", 0, 40, 1, "px"), PN(1, "Threshold", 0, 1, 2, ""), PN(2, "Highlight boost", 0, 8, 2, ""), PN(3, "Blades", 0, 9, 0, ""), PN(4, "Rotation", 0, 90, 0, DEG), PN(5, "Mix", 0, 1, 2, "") } },
		{ "filter", { PN(0, "Type (0 Soften, 1 Sharpen, 2 Laplace, 3 Sobel, 4 Prewitt, 5 Kirsch, 6 Emboss)", 0, 6, 0, ""), PN(1, "Strength", 0, 4, 2, ""), PN(2, "Mix", 0, 1, 2, "") } },
		{ "contrast_pop", { PN(0, "Amount", 0, 2, 2, ""), PN(1, "Radius", 2, 80, 0, "px"), PN(2, "Mix", 0, 1, 2, "") } },
		{ "jpeg_damage", { PN(0, "Size", 2, 32, 0, "px"), PN(1, "Quality", 0, 1, 2, ""), PN(2, "Color bleed", 0, 1, 2, ""), PN(3, "Corruption", 0, 1, 2, ""), PN(4, "Mix", 0, 1, 2, "") } },
		{ "watercolor", { PN(0, "Radius", 0.5, 16, 1, "px"), PN(1, "Edge darkening", 0, 1.5, 2, ""), PN(2, "Paper", 0, 1, 2, ""), PN(3, "Bleed", 0, 2, 2, ""), PN(4, "Saturation", 0, 2.5, 2, "x"), PN(5, "Mix", 0, 1, 2, "") } },
		{ "pencil_sketch", { PN(0, "Lines", 0, 3, 2, ""), PN(1, "Width", 0.5, 4, 1, "px"), PN(2, "Hatching", 0, 1.5, 2, ""), PN(3, "Color", 0, 1, 2, ""), PN(4, "Paper", 0, 1, 2, ""), PN(5, "Mix", 0, 1, 2, "") } },
		{ "lens_flare", { PN(0, "Center X", 0, 1, 2, ""), PN(1, "Center Y", 0, 1, 2, ""), PN(2, "Intensity", 0, 4, 2, "x"), PN(3, "Ghosts", 0, 2, 2, ""), PN(4, "Streak", 0, 2, 2, ""), PN(5, "Warmth", -1, 1, 2, ""), PB(6, "Hide when blocked"), PN(7, "Mix", 0, 1, 2, "") } },
		{ "drop_shadow", { PN(0, "Angle", 0, 360, 0, DEG), PN(1, "Distance", 0, 80, 0, "px"), PN(2, "Softness", 0, 30, 1, "px"), PN(3, "Opacity", 0, 1, 2, ""), PN(4, "Red", 0, 1, 2, ""), PN(5, "Green", 0, 1, 2, ""), PN(6, "Blue", 0, 1, 2, ""), PN(7, "Mix", 0, 1, 2, "") } },
		{ "prism", { PN(0, "Amount", 0, 60, 1, "px"), PB(1, "Lateral"), PN(2, "Mix", 0, 1, 2, "") } },
		{ "color_fill", { PN(0, "Red", 0, 1, 2, ""), PN(1, "Green", 0, 1, 2, ""), PN(2, "Blue", 0, 1, 2, ""), PN(3, "Blend (0 Normal, 1 Multiply, 2 Screen, 3 Overlay, 4 Add)", 0, 4, 0, ""), PN(4, "Mix", 0, 1, 2, "") } },
	};
	return all;
}

const Schema* FindSchema(const std::string& type) {
	static const std::unordered_map<std::string, const Schema*> index = [] {
		std::unordered_map<std::string, const Schema*> m;
		for (const Schema& s : Schemas()) m[s.type] = &s;
		return m;
	}();
	const auto it = index.find(type);
	return it == index.end() ? nullptr : it->second;
}

} // namespace

#undef PN
#undef PB
#undef DEG

int SchemaCount(const std::string& type) {
	const Schema* s = FindSchema(type);
	return s ? (int)s->rows.size() : 0;
}

const ParamDef* SchemaAt(const std::string& type, int row) {
	const Schema* s = FindSchema(type);
	return (s && row >= 0 && row < (int)s->rows.size()) ? &s->rows[(size_t)row] : nullptr;
}

// A label that ends in "(0 Name, 1 Name, ...)" lists the values of a choice (the Panorama card's
// ngParamInfo): split it out of the translated label, so each translation carries its own option names.
static void SplitChoices(const std::string& label, std::string& name, std::vector<std::pair<int, std::string>>& opts) {
	const size_t open = label.find('(');
	size_t close = label.size();
	while (close > 0 && label[close - 1] == ' ') --close;
	if (open == std::string::npos || close == 0 || label[close - 1] != ')' || open + 1 >= close - 1) return;
	std::string inner = label.substr(open + 1, close - 1 - (open + 1));
	std::vector<std::pair<int, std::string>> found;
	size_t pos = 0;
	while (pos <= inner.size()) {
		size_t comma = inner.find(',', pos);
		if (comma == std::string::npos) comma = inner.size();
		std::string part = inner.substr(pos, comma - pos);
		pos = comma + 1;
		while (!part.empty() && part.front() == ' ') part.erase(part.begin());
		size_t i = 0;
		if (i < part.size() && part[i] == '-') ++i;
		const size_t digits = i;
		while (i < part.size() && part[i] >= '0' && part[i] <= '9') ++i;
		if (i == digits || i >= part.size() || part[i] != ' ') return;
		const int value = std::atoi(part.substr(0, i).c_str());
		while (i < part.size() && part[i] == ' ') ++i;
		if (i >= part.size()) return;
		found.emplace_back(value, part.substr(i));
	}
	if (found.size() < 2) return;
	size_t end = open;
	while (end > 0 && label[end - 1] == ' ') --end;
	name = label.substr(0, end);
	opts = std::move(found);
}

const ParamInfo& Info(const ParamDef& def) {
	struct Cached {
		std::string source;  // the translated label this was split from
		ParamInfo info;
	};
	static std::unordered_map<const ParamDef*, Cached> cache;
	const char* tr = T(def.label);
	Cached& c = cache[&def];
	if (c.source != tr || c.info.name.empty()) {
		c.source = tr;
		c.info = ParamInfo();
		c.info.idx = def.idx;
		c.info.name = tr;
		c.info.min = def.min;
		c.info.max = def.max;
		c.info.dec = def.dec;
		c.info.unit = def.unit ? def.unit : "";
		c.info.isBool = def.isBool;
		if (!def.isBool) SplitChoices(c.source, c.info.name, c.info.opts);
	}
	return c.info;
}

std::string ParamText(const ParamInfo& info, float v) {
	if (info.isBool) return v > 0.5f ? T("On") : T("Off");
	if (!info.opts.empty()) {
		const int r = (int)std::lround(v);
		for (const auto& o : info.opts)
			if (o.first == r) return o.second;
		return std::to_string(r);
	}
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.*f", info.dec, (double)v);
	return std::string(buf) + info.unit;
}

int NextOption(const ParamInfo& info, float v) {
	const int r = (int)std::lround(v);
	for (size_t i = 0; i < info.opts.size(); ++i)
		if (info.opts[i].first == r) return info.opts[(i + 1) % info.opts.size()].first;
	return info.opts.empty() ? 0 : info.opts[0].first;
}

float DefaultParam(const std::string& type, int idx) {
	if (idx < 0 || idx >= 8) return 0.0f;
	struct DefEntry { const char* type; float p[8]; };
	static const std::unordered_map<std::string, std::array<float, 8>> table = [] {
		static const DefEntry rows[] = {
			{ "depth_range",          { 100.0f, 1400.0f, 150.0f, 0.0f } },
			{ "sky_mask",             { 18000.0f, 500.0f, 0.0f } },
			{ "player_matte",         { 0.0f, 1.0f, 0.0f, 0.0f, 0.0f } },
			{ "fog_mask",             { 320.0f, 2600.0f, 1.0f, 0.0f } },
			{ "luma_key",             { 0.65f, 0.15f, 0.0f } },
			{ "mask_combine",         { 0.0f } },
			{ "grade",                { 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f } },
			{ "glow",                 { 0.55f, 1.0f, 12.0f, 1.0f, 0.90f, 0.72f, 1.0f } },
			{ "outline",              { 2.5f, 0.25f, 1.0f, 0.78f, 0.22f, 0.95f } },
			{ "distortion",           { 1.0f, 0.35f, 14.0f, 2.0f, 0.35f, 1.0f } },
			{ "output",               { 1.0f } },
			{ "height_mask",          { -64.0f, 160.0f, 40.0f } },
			{ "hue_key",              { 120.0f, 30.0f, 15.0f, 0.15f } },
			{ "radial_mask",          { 0.5f, 0.5f, 0.3f, 0.2f, 1.0f } },
			{ "gradient_mask",        { 90.0f, 0.5f, 0.3f } },
			{ "edge_mask",            { 0.08f, 1.5f } },
			{ "noise_mask",           { 6.0f, 0.5f, 0.5f, 0.2f } },
			{ "player_radius",        { 260.0f, 140.0f } },
			{ "mask_feather",         { 6.0f } },
			{ "blur",                 { 10.0f, 1.0f } },
			{ "sharpen",              { 0.6f, 1.0f, 1.0f } },
			{ "vignette",             { 0.75f, 0.55f, 0.5f, 0.0f, 0.0f, 0.0f, 1.0f } },
			{ "film_grain",           { 0.08f, 1.5f, 0.0f, 1.0f } },
			{ "posterize",            { 6.0f, 1.0f } },
			{ "pixelate",             { 8.0f, 1.0f } },
			{ "duotone",              { 0.05f, 0.08f, 0.22f, 1.0f, 0.85f, 0.55f, 1.0f } },
			{ "lift_gamma_gain",      { 0.0f, 1.0f, 1.0f, 1.0f, 1.0f } },
			{ "hue_shift",            { 0.0f, 1.0f, 0.0f, 1.0f } },
			{ "depth_fog",            { 150.0f, 2000.0f, 1.6f, 0.6f, 0.65f, 0.7f, 1.0f } },
			{ "light_rays",           { 0.75f, 1.0f, 0.45f, 0.5f, 0.3f, 1.0f } },
			{ "scanlines",            { 360.0f, 0.3f, 0.1f, 0.0f, 1.0f } },
			{ "glitch",               { 0.5f, 24.0f, 4.0f, 0.5f, 1.0f } },
			{ "thermal",              { 2.0f, 1.2f, 1.0f, 0.2f, 1.5f, 0.0f, 0.5f, 1.0f } },
			{ "night_vision",         { 1.6f, 0.35f, 0.8f, 1.0f, 0.0f, 0.5f, 1.0f } },
			{ "ink_lines",            { 0.3f, 0.8f, 0.0f, 1.0f } },
			{ "invert",               { 1.0f } },
			{ "halftone",             { 8.0f, 45.0f, 1.0f } },
			{ "depth_blur",           { 400.0f, 220.0f, 8.0f, 1.0f } },
			{ "color_fill",           { 1.0f, 0.45f, 0.2f, 0.0f, 0.6f } },
			{ "box_mask",             { 0.5f, 0.5f, 0.4f, 0.3f, 0.0f, 0.05f } },
			{ "lens_distortion",      { 0.2f, 0.03f, 1.0f, 1.0f } },
			{ "directional_blur",     { 0.0f, 24.0f, 1.0f } },
			{ "radial_blur",          { 0.5f, 0.5f, 0.15f, 0.0f, 1.0f } },
			{ "glare",                { 0.0f, 0.85f, 0.2f, 1.0f, 0.0f, 1.0f } },
			{ "halation",             { 0.6f, 18.0f, 0.9f, 1.0f, 0.25f, 0.08f, 1.0f } },
			{ "chromatic_aberration", { 4.0f, 0.0f, 1.0f, 1.0f } },
			{ "kuwahara",             { 4.0f, 1.0f } },
			{ "cel_shade",            { 4.0f, 2.0f, 1.0f, 0.04f, 0.35f, 0.35f, 1.25f, 1.0f } },
			{ "refraction",           { 0.6f, 8.0f, 0.6f, 0.3f, 0.0f, 1.0f } },
			{ "film_damage",          { 0.5f, 0.5f, 0.3f, 0.3f, 0.2f, 1.0f } },
			{ "tilt_shift",           { 0.55f, 0.15f, 10.0f, 1.2f, 1.0f } },
			{ "tonemap",              { 0.0f, 1.0f, 0.0f, 1.0f } },
			{ "split_tone",           { 210.0f, 0.35f, 35.0f, 0.3f, 0.0f, 1.0f } },
			{ "mirror",               { 0.0f, 6.0f, 0.0f, 1.0f } },
			{ "analog_damage",        { 0.4f, 0.3f, 0.5f, 0.4f, 1.0f } },
			{ "color_key",            { 0.2f, 0.6f, 0.2f, 0.18f, 0.1f } },
			{ "normal_mask",          { 0.0f, 0.35f, 0.2f } },
			{ "mask_edge",            { 4.0f, 0.3f } },
			{ "silhouette",           { 1.0f, 0.16f, 0.3f, 0.0f, 0.0f, 0.8f, 1.0f } },
			{ "letterbox",            { 2.39f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f } },
			{ "camera_shake",         { 10.0f, 0.5f, 1.2f, 1.0f, 0.5f, 1.0f } },
			{ "warp",                 { 0.0f, 0.5f, 0.35f, 0.5f, 0.5f, 10.0f, 1.0f, 1.0f } },
			{ "transform",            { 1.2f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f } },
			{ "echo_trails",          { 0.88f, 0.0f, 1.0f } },
			{ "stop_motion",          { 8.0f, 1.0f } },
			{ "color_ramp",           { 0.0f, 0.0f, 1.0f, 0.0f, 1.0f } },
			{ "bokeh_blur",           { 12.0f, 0.7f, 3.0f, 6.0f, 15.0f, 1.0f } },
			{ "filter",               { 3.0f, 1.0f, 1.0f } },
			{ "contrast_pop",         { 0.6f, 24.0f, 1.0f } },
			{ "jpeg_damage",          { 8.0f, 0.35f, 0.6f, 0.15f, 1.0f } },
			{ "watercolor",           { 5.0f, 0.6f, 0.5f, 0.5f, 1.15f, 1.0f } },
			{ "pencil_sketch",        { 1.0f, 1.5f, 0.7f, 0.0f, 0.5f, 1.0f } },
			{ "lens_flare",           { 0.72f, 0.28f, 1.0f, 0.6f, 0.5f, 0.0f, 1.0f, 1.0f } },
			{ "drop_shadow",          { 135.0f, 14.0f, 6.0f, 0.6f, 0.0f, 0.0f, 0.0f, 1.0f } },
			{ "prism",                { 12.0f, 0.0f, 1.0f } },
		};
		std::unordered_map<std::string, std::array<float, 8>> m;
		for (const DefEntry& r : rows) {
			std::array<float, 8> a{};
			for (int i = 0; i < 8; ++i) a[(size_t)i] = r.p[i];
			m.emplace(r.type, a);
		}
		return m;
	}();
	const auto it = table.find(type);
	return it == table.end() ? 0.0f : it->second[(size_t)idx];
}

bool NodeAtDefault(const NodesModel::Node& n) {
	const int rows = SchemaCount(n.type);
	for (int i = 0; i < rows; ++i) {
		const ParamDef* def = SchemaAt(n.type, i);
		if (!def || def->idx < 0 || def->idx >= 8) continue;
		if (std::fabs(n.p[def->idx] - DefaultParam(n.type, def->idx)) > 1e-3f) return false;
	}
	return true;
}

} // namespace NodesData
} // namespace Ui
} // namespace Filmmaker
