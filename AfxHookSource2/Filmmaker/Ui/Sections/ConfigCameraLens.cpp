// Config › Camera: the card bodies for Depth of Field, Lens Flare and Lens Rain. Ported from
// Panorama/ConfigHudLensTabJs.h. Every control writes one lens parameter through
// `mirv_filmmaker lens set <key> <value> quiet`; the keys and ranges are the table in
// Lens/LensFxMath.h. Controls that mean nothing for the current choice (Zones against Manual, a shape
// without blades) are disabled in place rather than hidden, so nothing moves under the pointer.

#include "ConfigCameraUi.h"

namespace Filmmaker {
namespace Ui {
namespace CfgCam {

namespace {

struct Choice { const char* key; const char* name; };

// A "Look" dropdown: a complete preset for one lens group. It never switches the effect on or off, and
// there is no current preset to show, so the field reads "Choose...".
void LookRow(PanelCtx& c, Column& col, const char* id, const Choice* items, int n, const char* group, const char* tip) {
	const char* names[8];
	for (int i = 0; i < n && i < 8; ++i) names[i] = T(items[i].name);
	const int picked = PickRow(col, id, T("Look"), names, n, -1, T("Choose\xE2\x80\xA6"), true, tip);
	if (picked >= 0) c.act.Run("mirv_filmmaker lens preset %s %s quiet", group, items[picked].key);
}

} // namespace

// ---------------------------------------------------------------------------------------------- depth of field

void DofCard(PanelCtx& c, Column& col) {
	const LensModel& L = c.m.configCamera.lens;

	// What to show instead of the picture: the fastest way to see where focus really is.
	{
		const char* shows[] = { T("Picture"), T("Blur map"), T("Focus"), T("Zebra") };
		int show = std::clamp((int)std::lround(L[LensModel::DofDebug]), 0, 3);
		if (SegmentedRow("show", col, T("Show"), shows, 4, show)) c.act.Run("mirv_filmmaker lens set dof.debug %d quiet", show);
		Tooltip(T("Blur map: foreground blur orange, background blur blue. Focus: what is sharp turns magenta. Zebra: stripes over what is sharp, on the finished picture."));
	}

	const bool zone = L.On(LensModel::DofMode), autoFocus = L.On(LensModel::DofAuto), follow = L.On(LensModel::DofFollowFov);
	const bool dofOn = L.On(LensModel::DofOn);

	// FOCUS: what is sharp and how strongly the rest blurs.
	if (Group(c, col, "config.camera.dof.focus", T("Focus"), true)) {
		static const Choice looks[] = { { "cinematic", TX("Cinematic") }, { "anamorphic", TX("Anamorphic") }, { "portrait", TX("Portrait") },
			{ "miniature", TX("Miniature") }, { "hearts", TX("Hearts") }, { "stars", TX("Stars") } };
		LookRow(c, col, "look", looks, 6, "dof",
			TX("Sets focus, blur and bokeh shape together, replacing the current values. Does not switch the effect on or off."));

		// One row for the three ways to choose what is sharp: dof.mode (lens or zones) and dof.auto.
		{
			const char* methods[] = { T("Manual"), T("Auto"), T("Zones") };
			int method = zone ? 2 : (autoFocus ? 1 : 0);
			if (SegmentedRow("method", col, T("Focus"), methods, 3, method)) {
				c.act.Run("mirv_filmmaker lens set dof.mode %d quiet", method == 2 ? 1 : 0);
				c.act.Run("mirv_filmmaker lens set dof.auto %d quiet", method == 1 ? 1 : 0);
			}
			Tooltip(T("Manual: you set one sharp distance. Auto: focuses on whatever is in the middle of the screen. Zones: you say where sharp starts and ends."));
		}
		LensValueRow(c, col, LensModel::DofFocus, { "focus", TX("Focus distance"), 10.0f, 3000.0f, 0, "u", false,
			TX("How far from the camera is perfectly sharp, in world units (1 unit is about 2.5 cm).") }, !zone && !autoFocus);
		LensValueRow(c, col, LensModel::DofFocusSpeed, { "fspeed", TX("Focus speed"), 0.25f, 30.0f, 2, "", false,
			TX("How fast autofocus moves to a new distance. 30 jumps instantly.") }, autoFocus && !zone);
		LensValueRow(c, col, LensModel::DofFstop, { "fstop", TX("Aperture"), 0.7f, 16.0f, 1, "", false,
			TX("The f-stop. Lower is a wider opening and a shallower focus: f/1.4 is creamy, f/8 keeps most of the scene sharp.") }, !zone);

		// The lens behind Manual and Auto: its focal length is the camera's own (from the field of view
		// the frame is drawn with) or a set one. Zones does not use these.
		{
			const bool live = follow && dofOn && L.focalNow > 0.0f;
			LensToggleRow(c, col, "follow", TX("Follow FOV"), LensModel::DofFollowFov,
				TX("Takes the focal length from the field of view, like a zoom lens: a lower FOV blurs the background more. CS2\xE2\x80\x99s 90 FOV is about 14 mm, so expect little blur."),
				!zone, live ? TF("{0} mm at {1}\xC2\xB0", (int)std::lround(L.focalNow), (int)std::lround(L.hfov)) : nullptr);
		}
		LensValueRow(c, col, LensModel::DofFocalLength, { "focal", TX("Focal length"), 10.0f, 300.0f, 0, "mm", false,
			TX("In millimetres on a full-frame camera. Longer blurs the background more: 35 mm is wide, 50 mm normal, 85 to 135 mm portrait.") }, !zone && !follow);
		LensValueRow(c, col, LensModel::DofForeground, { "fg", TX("Foreground blur"), 0.0f, 100.0f, 0, "%", true,
			TX("How much blur in front of the focus distance is kept. 100% is a real lens; Off keeps the foreground sharp.") }, !zone);
		LensValueRow(c, col, LensModel::DofRange, { "range", TX("Sharp band"), 0.0f, 1000.0f, 0, "u", true,
			TX("How far around the focus distance stays fully sharp, in world units. Raise it to keep a whole player sharp.") }, !zone);
		LensValueRow(c, col, LensModel::DofNearStart, { "ns", TX("Near: fully blurred"), 0.0f, 2000.0f, 0, "u", false,
			TX("At this distance and closer the foreground is blurred as much as it ever gets.") }, zone);
		LensValueRow(c, col, LensModel::DofNearEnd, { "ne", TX("Near: sharp from"), 0.0f, 2000.0f, 0, "u", false,
			TX("The foreground blur fades out and everything is sharp from here.") }, zone);
		LensValueRow(c, col, LensModel::DofFarStart, { "fs", TX("Far: sharp until"), 0.0f, 6000.0f, 0, "u", false,
			TX("Sharp up to this distance, then the background starts to blur.") }, zone);
		LensValueRow(c, col, LensModel::DofFarEnd, { "fe", TX("Far: fully blurred"), 0.0f, 12000.0f, 0, "u", false,
			TX("At this distance and beyond the background is blurred as much as it ever gets.") }, zone);
		LensValueRow(c, col, LensModel::DofMaxBlur, { "maxblur", TX("Largest blur"), 1.0f, 90.0f, 0, "px", false,
			TX("Radius of the biggest blur, in pixels at 1080p. Scales with resolution.") });
		LensToggleRow(c, col, "weapon", TX("Blur the weapon"), LensModel::DofWeapon,
			TX("Off keeps the first-person weapon sharp; on blurs it as if held about 30 units from the lens."), !zone);
	}

	// BOKEH: what one point of light becomes. The gamma comes first: it is what makes the shape show.
	if (Group(c, col, "config.camera.dof.bokeh", T("Bokeh"), true)) {
		const int shape = std::clamp((int)std::lround(L[LensModel::DofShape]), 0, 5);
		LensValueRow(c, col, LensModel::DofGamma, { "gamma", TX("Bokeh gamma"), 0.0f, 12.0f, 1, "", true,
			TX("Makes small bright lights blur into clear discs in the shape below. Raise it until the shape shows; 0 is a plain soft blur.") });
		{
			const char* shapes[] = { T("Circle"), T("Polygon"), T("Star"), T("Heart"), T("Ring"), T("Custom") };
			const int picked = OptionGrid(col, "shape", T("Shape"), shapes, 6, 3, shape, true, nullptr, 0,
				TX("The shape out-of-focus lights take. Ring is a mirror lens; Custom uses a shape below or your own image."));
			if (picked >= 0) c.act.Run("mirv_filmmaker lens set dof.shape %d quiet", picked);
		}
		LensValueRow(c, col, LensModel::DofBlades, { "blades", TX("Blades"), 3.0f, 12.0f, 0, "", false,
			TX("How many aperture blades (Polygon) or points (Star).") }, shape == 1 || shape == 2);
		LensValueRow(c, col, LensModel::DofRoundness, { "round", TX("Blade curve"), -1.0f, 1.0f, 2, "", true,
			TX("0 is a hard polygon, 1 is a circle. Below 0 the blades bend inward into a star."), true }, shape == 1);
		LensValueRow(c, col, LensModel::DofRotation, { "rot", TX("Rotation"), -180.0f, 180.0f, 0, kDegree, false,
			TX("Turns the shape clockwise around its centre."), true }, shape == 1 || shape == 2 || shape == 3 || shape == 5);
		LensValueRow(c, col, LensModel::DofSqueeze, { "squeeze", TX("Anamorphic squeeze"), 1.0f, 3.0f, 2, kTimes, false,
			TX("Stretches every disc into a tall oval, the way an anamorphic cinema lens does. 1.00 is round.") });
		LensValueRow(c, col, LensModel::DofEdge, { "rim", TX("Rim"), -1.0f, 3.0f, 2, "", true,
			TX("How light spreads across each disc. Above 0 the edge is brighter; below 0 the middle is, for a soft disc. 0 is even.") });
		{
			static const Choice masks[] = { { "diamond", TX("Diamond") }, { "cross", TX("Cross") }, { "crescent", TX("Crescent") },
				{ "clover", TX("Clover") }, { "smile", TX("Smiley") } };
			const char* names[5];
			int sel = -1;
			for (int i = 0; i < 5; ++i) {
				names[i] = T(masks[i].name);
				if (L.irisMask == masks[i].key) sel = i;
			}
			const int picked = OptionGrid(col, "mask", T("Custom shape"), names, 5, 5, sel, shape == 5, nullptr, 0,
				TX("The shapes Custom can use. Your own black-and-white image works too: run  mirv_filmmaker lens iris file <path>  in the console (white passes light)."));
			if (picked >= 0) c.act.Run("mirv_filmmaker lens iris mask %s quiet", masks[picked].key);
		}
		{
			const char* quality[] = { T("Low"), T("Medium"), T("High") };
			int q = std::clamp((int)std::lround(L[LensModel::DofQuality]), 0, 2);
			if (SegmentedRow("quality", col, T("Quality"), quality, 3, q)) c.act.Run("mirv_filmmaker lens set dof.quality %d quiet", q);
			Tooltip(T("Higher makes big blurs smoother and shapes crisper, but is slower."));
		}
	}
}

// ---------------------------------------------------------------------------------------------- lens flare

void FlareCard(PanelCtx& c, Column& col) {
	const LensModel& L = c.m.configCamera.lens;

	LensToggleRow(c, col, "only", TX("Flare only"), LensModel::FlareDebug,
		TX("Shows the flare on black, so you can judge and tune it without the scene behind it."));

	// LOOK: a look preset, the intensity and threshold, and the amount of each part of the flare.
	if (Group(c, col, "config.camera.flare.look", T("Look"), true)) {
		static const Choice looks[] = { { "cinematic", TX("Cinematic") }, { "anamorphic", TX("Anamorphic") }, { "classic", TX("Classic") },
			{ "star", TX("Star") }, { "dreamy", TX("Dreamy") } };
		LookRow(c, col, "look", looks, 5, "flare",
			TX("Sets every flare part and colour, replacing the current values. Does not switch the effect on or off."));
		LensValueRow(c, col, LensModel::FlareIntensity, { "intensity", TX("Intensity"), 0.0f, 2.0f, 2, kTimes, true,
			TX("How strong the whole flare is. It brightens smoothly and can never push a normal frame to white.") });
		LensValueRow(c, col, LensModel::FlareThreshold, { "threshold", TX("Source threshold"), 0.75f, 1.0f, 2, "", false,
			TX("How bright a light must be to flare. 0.85 catches lamps and the sun, 0.95 only white hot spots, 1.00 none. Sky and walls never flare.") });
		LensValueRow(c, col, LensModel::FlareGhosts, { "ghosts", TX("Ghosts"), 0.0f, 8.0f, 0, "", true,
			TX("How many reflections trail from each light, along a line through the middle of the frame.") });
		LensValueRow(c, col, LensModel::FlareHalo, { "halo", TX("Halo"), 0.0f, 2.0f, 2, kTimes, true,
			TX("A faint ring around the middle of the frame that passes through each light.") });
		LensValueRow(c, col, LensModel::FlareStreak, { "streak", TX("Streak"), 0.0f, 3.0f, 2, kTimes, true,
			TX("The long horizontal line a cinema anamorphic lens draws through every light.") });
		LensValueRow(c, col, LensModel::FlareStar, { "spikes", TX("Spikes"), 0.0f, 3.0f, 2, kTimes, true,
			TX("Thin spikes running out of every light, the way a stopped-down lens diffracts it.") });
		LensValueRow(c, col, LensModel::FlareGlow, { "glow", TX("Glow"), 0.0f, 3.0f, 2, kTimes, true,
			TX("A soft veil of glare around each light, like light bouncing inside the lens.") });
	}

	// DETAIL: the streak length, the aperture blades, the sun, dirt and the two colours.
	if (Group(c, col, "config.camera.flare.detail", T("Detail"), true)) {
		LensValueRow(c, col, LensModel::FlareStreakLen, { "streaklen", TX("Streak length"), 0.05f, 1.0f, 2, "", false,
			TX("How far the streak reaches across the frame.") });
		LensValueRow(c, col, LensModel::FlareBlades, { "blades", TX("Aperture blades"), 3.0f, 12.0f, 0, "", false,
			TX("Sets the shape of every ghost and how many spikes a light gets. Six blades make hexagon ghosts and six spikes; an odd number makes twice as many spikes.") });
		LensValueRow(c, col, LensModel::FlareSun, { "sun", TX("Sun"), 0.0f, 2.0f, 2, kTimes, true,
			TX("How strongly the sun flares, even on a bright sky. Walls and smoke in front of it block it. 0 treats it like any other light.") });
		LensToggleRow(c, col, "sunonly", TX("Sun only"), LensModel::FlareSunOnly,
			TX("Only the sun flares; lamps and other bright spots are left out."));
		LensValueRow(c, col, LensModel::FlareDirt, { "dirt", TX("Lens dirt"), 0.0f, 1.0f, 2, "", true,
			TX("Smudges on the lens that light up where flare falls on them. For your own dirt image, type  mirv_filmmaker lens dirt <path>  in the console.") });

		// The two palettes are the engine's (Lens/LensFxMath.h: FlareTintColor, StreakTintColor).
		static const ImU32 flareColors[8] = { Rgb(0xffd9b8), Rgb(0xffffff), Rgb(0xffc857), Rgb(0xb8d4ff), Rgb(0x7fe0d4),
			Rgb(0xffa6c4), Rgb(0xc4a6ff), Rgb(0xff8a5c) };
		const char* flareNames[8] = { T("warm"), T("white"), T("gold"), T("cool"), T("teal"), T("rose"), T("violet"), T("ember") };
		const int tint = Swatches(col, "tint", T("Flare colour"), flareColors, flareNames, 8, (int)std::lround(L[LensModel::FlareTint]));
		if (tint >= 0) c.act.Run("mirv_filmmaker lens set flare.tint %d quiet", tint);

		static const ImU32 streakColors[6] = { Rgb(0x5c94ff), Rgb(0x5cf0ff), Rgb(0xffffff), Rgb(0xffb14d), Rgb(0xff5c5c), Rgb(0xff5cd8) };
		const char* streakNames[6] = { T("blue"), T("cyan"), T("white"), T("amber"), T("red"), T("magenta") };
		const int streak = Swatches(col, "streaktint", T("Streak colour"), streakColors, streakNames, 6, (int)std::lround(L[LensModel::FlareStreakTint]));
		if (streak >= 0) c.act.Run("mirv_filmmaker lens set flare.streakTint %d quiet", streak);
	}
}

// ---------------------------------------------------------------------------------------------- lens rain

void RainCard(PanelCtx& c, Column& col) {
	const LensModel& L = c.m.configCamera.lens;

	// Lens water follows the active scene rain; the lens switch controls the glass separately.
	{
		bool on = L.rainPreview;
		if (SwitchRow("only", col, T("Rain only"), on, on ? T("On") : T("Off")))
			c.act.Run("mirv_filmmaker lens rain preview toggle quiet");
		Tooltip(T("Shows the drops on black. Needs Lens Rain and scene rain on."));
	}

	if (Group(c, col, "config.camera.rain.drops", T("Drops"), true)) {
		static const Choice looks[] = { { "drizzle", TX("Drizzle") }, { "rain", TX("Rain") }, { "storm", TX("Storm") }, { "windscreen", TX("Windscreen") } };
		LookRow(c, col, "look", looks, 4, "rain", TX("Sets every lens-rain value, replacing the current ones. Does not switch the effect on or off."));
		LensValueRow(c, col, LensModel::RainAmount, { "amount", TX("Amount"), 0.0f, 100.0f, 0, "%", true,
			TX("How much rain reaches the lens. 0 lands no new drops; the ones already there stay until they run off or dry.") });
		LensValueRow(c, col, LensModel::RainVisibility, { "visibility", TX("Visibility"), 0.0f, 2.0f, 2, kTimes, false,
			TX("Strength of the violet-tinted edges on drops and trails. At zero, the water still bends the scene.") });
		LensValueRow(c, col, LensModel::RainSize, { "size", TX("Drop size"), 0.3f, 3.0f, 2, kTimes, false,
			TX("Size of the water drops on the lens.") });
		LensValueRow(c, col, LensModel::RainSlide, { "slide", TX("Slide"), 0.0f, 2.0f, 2, kTimes, true,
			TX("How easily the camera motion and gravity move the drops. 0 keeps every drop where it landed; 2 sends them flying at the first move.") });
		LensValueRow(c, col, LensModel::RainTrails, { "trails", TX("Trails"), 0.0f, 1.0f, 2, "", true,
			TX("How far back you can see the water left by moving drops and how long it stays on the glass.") });
		LensValueRow(c, col, LensModel::RainImpact, { "impact", TX("Impact"), 0.0f, 2.0f, 2, kTimes, true,
			TX("How many more drops hit the lens while the camera moves forward, as when you run into the rain.") });
		LensValueRow(c, col, LensModel::RainRefraction, { "refraction", TX("Refraction"), 0.0f, 2.0f, 2, kTimes, true,
			TX("How far drops and trails bend the scene underneath. At zero, the image stays in place.") });
		LensValueRow(c, col, LensModel::RainBlur, { "softness", TX("Softness"), 0.0f, 1.0f, 2, "", false,
			TX("How far out of focus the drops are. 0 is sharp.") });
		{
			const char* labels[] = { T("Wipe the lens") };
			const ButtonKind kinds[] = { ButtonKind::Plain };
			if (ButtonsRow("wipe", col, "", labels, kinds, 1) == 0) c.act.Run("mirv_filmmaker lens rain clear quiet");
		}
	}
}

} // namespace CfgCam
} // namespace Ui
} // namespace Filmmaker
