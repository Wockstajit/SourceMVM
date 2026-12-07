#pragma once

// Config › Effects: what the Effects section reads. Filled by Host/ModelEffects.cpp in the game and by
// UiMockupNative/standins/EffectsStandin.cpp in the mockup. Every field is a value the Panorama Config
// panel's state JSON carried for the EFFECTS tab (Panorama/ConfigHud.cpp: ParticleFx, MirvColors,
// SmokeAppearance, WorldModulation, WorldWarp); the section writes back only through console lines.
//
// Engine-free.

#include <string>

namespace Filmmaker {
namespace Ui {

struct EffectsModel {
	// ---- PARTICLE PACKS (Movie/ParticleFx.h) ------------------------------------------------------
	enum FxCategory : int { Impacts = 0, Tracers, WeaponFx, Explosions, BombFx, Molotov, Flashbang, FxCategoryCount };
	// The three modes a category can be in. The engine's legacy "less" and "more" read as On.
	enum FxMode : int { FxOff = 0, FxOn = 1, FxModern = 2 };
	// The console word of a category (`mirv_filmmaker fx set <word> <mode> quiet`).
	static const char* FxWord(int cat) {
		static const char* const words[FxCategoryCount] = { "impacts", "tracers", "weaponfx", "explosions", "bombfx", "molotov", "flashbang" };
		return (cat >= 0 && cat < FxCategoryCount) ? words[cat] : "";
	}

	bool fxOn = false;               // the master switch
	bool fxReady = true;             // the pack is installed (and the lights it needs are ready)
	int fxMode[FxCategoryCount] = {};
	bool moneyShot = false;
	bool flashBlind = true;          // flashbangs blind (the CS2 default)
	bool mollyLights = false, flashLights = false, heLights = false;

	// ---- ATMOSPHERE ----------------------------------------------------------------------------------
	// Smoke colour per team, as the backend names it: "default", "white", "red", ... or "r g b".
	std::string smokeT = "default", smokeCt = "default";

	// The smoke's own look (World/SmokeAppearance.h); the defaults are the native values.
	bool smokeLook = false;          // "Custom appearance" is on
	bool smokeLookReady = false;     // a supported smoke renderer is in use
	float smokeDensity = 0.85f, smokeWispy = 0.0f, smokeNoise = 0.8f;
	float smokeScaleLow = 3.0f, smokeStrengthLow = 0.5f, smokeScaleHigh = 7.0f, smokeStrengthHigh = 0.35f;
	float smokeSpeed = 1.5f, smokeBoil = -0.3f, smokeRayStep = 6.0f;
	float smokeSpread = 1.0f, smokeVoxelSize = 20.0f, smokeResolution = 32.0f;

	// World tint (World/WorldModulation.h): the world category's colour and the shared strength.
	bool tintOn = false;
	int tintRgb[3] = { 255, 255, 255 };
	float tintStrength = 1.0f;
	// The sun's tint (Config › Look), for "Match sun".
	int sunTint[3] = { 255, 255, 255 };

	// ---- WORLD EFFECTS (WorldWarp/WorldWarp.h) -------------------------------------------------------
	enum WarpMode : int { WarpOff = 0, LittlePlanet, Inception, RollingHorizon, WorldWave, WorldFold, WarpModeCount };
	static const char* WarpWord(int mode) {
		static const char* const words[WarpModeCount] = { "off", "littleplanet", "inception", "horizon", "wave", "fold" };
		return (mode >= 0 && mode < WarpModeCount) ? words[mode] : "off";
	}
	struct WorldWarp {
		int mode = WarpOff;          // WarpMode
		bool on = false;
		float planetScale = 1.15f, planetSpin = 0.0f, planetTilt = 0.0f, planetConformal = 0.85f, planetRimSoftness = 0.25f;
		float horizonBend = 0.85f, horizonFlatRadius = 260.0f, horizonCurve = 2.0f;
		float waveHeight = 140.0f, waveLength = 650.0f, waveSpeed = 2.5f, waveDirection = 0.0f, waveFlatRadius = 120.0f;
		bool waveRadial = false;
		float foldAngle = 72.0f, foldAxisYaw = 0.0f, foldOffset = 280.0f, foldSoftness = 160.0f;
		bool foldFlipSide = false;
		bool useSceneOrigin = false;
		float origin[3] = {};
	} warp;

	// ---- the tab footer -------------------------------------------------------------------------------
	bool keepEffects = true;         // "Keep between demos"
};

} // namespace Ui
} // namespace Filmmaker
