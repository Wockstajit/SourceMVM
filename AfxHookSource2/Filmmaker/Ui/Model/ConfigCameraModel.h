#pragma once

// Config › Camera (with the lens settings): what the config camera section reads. Filled by
// Host/ModelConfigCamera.cpp in the game and by UiMockupNative/standins/ConfigCameraStandin.cpp in
// the mockup. Every field is a value the Panorama Config panel's state JSON carried for the CAMERA
// tab (Panorama/ConfigHud.cpp and the modules' AppendStateJson); the section writes back only through
// console lines.
//
// Engine-free.

#include <string>
#include <vector>

namespace Filmmaker {
namespace Ui {

// One weapon hinge (Movie/WeaponPivot.h): where a weapon rotates from, per weapon class. Weapon Recoil
// and Weapon Bob each own one.
struct WeaponPivotModel {
	static constexpr int kClasses = 7;
	static const char* ClassName(int i) {
		static const char* const names[kClasses] = { "rifle", "smg", "pistol", "shotgun", "sniper", "knife", "utility" };
		return (i >= 0 && i < kClasses) ? names[i] : "";
	}
	std::string liveClass;            // the class of the gun in shot ("" when none or not one of the seven)
	std::string weapon;               // its classname, "weapon_ak47"
	bool known[kClasses] = {};        // the table has an entry for this class
	float table[kClasses][3] = {};    // forward, right, up per class
	bool marker = false;              // the marker orb is pinned on
	bool markerShowing = false;
	bool isDefault = true;            // every hinge is on its shipped value

	// Index of liveClass in the seven, -1 when there is none.
	int LiveIndex() const {
		for (int i = 0; i < kClasses; ++i)
			if (liveClass == ClassName(i)) return i;
		return -1;
	}
};

// Every lens parameter the CAMERA tab touches, by its `mirv_filmmaker lens set <key>` name. Values are
// the engine's own (Lens/LensFxMath.h): switches are 0 or 1, shapes and tints are indices.
#define UI_LENS_KEYS(X) \
	X(DofOn, "dof.on") X(DofMode, "dof.mode") X(DofAuto, "dof.auto") X(DofFocusSpeed, "dof.focusSpeed") \
	X(DofFocus, "dof.focus") X(DofFstop, "dof.fstop") X(DofRange, "dof.range") X(DofFollowFov, "dof.followFov") \
	X(DofFocalLength, "dof.focalLength") X(DofForeground, "dof.foreground") X(DofMaxBlur, "dof.maxBlur") \
	X(DofNearStart, "dof.nearStart") X(DofNearEnd, "dof.nearEnd") X(DofFarStart, "dof.farStart") \
	X(DofFarEnd, "dof.farEnd") X(DofShape, "dof.shape") X(DofBlades, "dof.blades") X(DofRotation, "dof.rotation") \
	X(DofRoundness, "dof.roundness") X(DofSqueeze, "dof.squeeze") X(DofEdge, "dof.edge") X(DofGamma, "dof.gamma") \
	X(DofQuality, "dof.quality") X(DofWeapon, "dof.weapon") X(DofDebug, "dof.debug") \
	X(FlareOn, "flare.on") X(FlareIntensity, "flare.intensity") X(FlareThreshold, "flare.threshold") \
	X(FlareGhosts, "flare.ghosts") X(FlareHalo, "flare.halo") X(FlareStreak, "flare.streak") \
	X(FlareStreakLen, "flare.streakLen") X(FlareStar, "flare.star") X(FlareBlades, "flare.blades") \
	X(FlareGlow, "flare.glow") X(FlareSun, "flare.sun") X(FlareSunOnly, "flare.sunOnly") X(FlareDirt, "flare.dirt") \
	X(FlareTint, "flare.tint") X(FlareStreakTint, "flare.streakTint") X(FlareDebug, "flare.debug") \
	X(RainOn, "rain.on") X(RainAmount, "rain.amount") X(RainSize, "rain.size") X(RainSlide, "rain.slide") \
	X(RainTrails, "rain.trails") X(RainImpact, "rain.impact") X(RainRefraction, "rain.refraction") \
	X(RainBlur, "rain.blur") X(RainVisibility, "rain.visibility")

struct LensModel {
	enum Key : int {
#define UI_LENS_ENUM(name, key) name,
		UI_LENS_KEYS(UI_LENS_ENUM)
#undef UI_LENS_ENUM
		Count
	};
	static const char* KeyName(int k) {
		static const char* const names[] = {
#define UI_LENS_NAME(name, key) key,
			UI_LENS_KEYS(UI_LENS_NAME)
#undef UI_LENS_NAME
		};
		return (k >= 0 && k < Count) ? names[k] : "";
	}
	float v[Count] = {};

	float operator[](int k) const { return v[k]; }
	bool On(int k) const { return v[k] > 0.5f; }

	bool dofDefault = true;           // each group's values and switch are at their defaults
	bool flareDefault = true;
	bool rainDefault = true;
	bool rainPreview = false;         // "Rain only"
	std::string irisMask;             // the built-in custom iris loaded: "diamond", "cross", ... or ""
	float hfov = 0.0f;                // the view and focal length of the last lens frame (0 before the first)
	float focalNow = 0.0f;
};

struct ConfigCameraModel {
	struct SmoothView {
		bool on = false;
		bool fisheye = false;          // lives on this card (its own pass, its own command)
		bool falling = false, jumping = false, healthSway = false;
		bool tiltEnabled = false, tiltInvert = false;
		float breathX = 1.0f, breathY = 1.0f;
		float standAmp = 0.0f, walkAmp = 0.0f, runAmp = 0.0f;   // degrees
		float tilt = 0.0f, tiltSpeed = 1.0f;
		bool isDefault = true;         // and the fisheye is off
	} smoothView;

	struct Handheld {
		bool on = false;
		bool viewmodelDecoupled = false;
		bool centerLockOn = false;
		float centerLock = 100.0f;     // percent
		float drift = 0.0f, driftDir = 0.0f, tilt = 0.0f, variance = 0.0f;
		float curve = 0.0f, speed = 100.0f;
		float regrip = 0.0f, period = 10.0f;   // percent, seconds
		std::string idle, walk, run;   // the recorded curve per movement state: "THE_ZEEK_2D", ...
		bool isDefault = true;
	} handheld;

	struct Recoil {
		bool on = false;
		float amount = 0.0f, punch = 0.0f, rotation = 0.0f, snap = 100.0f, recovery = 100.0f;
		float camRot = 0.0f, camPos = 0.0f, camRoll = 0.0f;   // shares of the kick the camera takes
		std::string style = "style3";  // style3 grounded, style1 springy, style2 snappy
		std::string scope = "all";     // "all", "slot", "type"
		std::string scopeKey;
		bool scopeOwn = false;         // the selected scope has settings of its own
		bool scopeCovers = true;       // the selected scope covers the gun in shot
		int overrides = 0;
		std::string live, liveType, liveSlot;   // the gun in shot, as the engine last reported it
		struct Preset {
			std::string name, scope, key;
		};
		std::vector<Preset> presets;
		bool isDefault = true;
		WeaponPivotModel pivot;
	} recoil;

	struct Bob {
		bool on = false;
		float amount = 0.0f, sway = 0.0f, tilt = 0.0f, rate = 100.0f, stepSync = 0.0f;
		float lookSway = 0.0f, inertia = 0.0f, idle = 0.0f, cameraShare = 0.0f;
		bool isDefault = true;
		WeaponPivotModel pivot;
	} bob;

	struct Viewmodel {
		bool perPlayer = true;         // every player keeps the viewmodel the game built for them
		bool leftHanded = false;
		bool ogViewmodel = false;      // Bowie knife: hide left arm like classic viewmodel
		bool fpLegs = true;            // CS2's first-person legs are drawn
		bool camFovOn = false;         // the shot's own field of view (mirv_fov) is set
		float camFov = 90.0f;          // whole degrees
		float fov = 68.0f;             // the weapon's
		float x = 0.0f, y = 0.0f, z = 0.0f;
		bool isDefault = true;         // and the shot's FOV is the game's
		bool ownX = false, ownY = false, ownZ = false, ownFov = false, ownLeftHanded = false;
	} viewmodel;

	LensModel lens;

	bool keepCamera = true;            // "Keep between demos"
};

} // namespace Ui
} // namespace Filmmaker
