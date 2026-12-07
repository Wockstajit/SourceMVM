// Fills Ui::EffectsModel from the features the Panorama EFFECTS tab mirrored (Panorama/ConfigHud.cpp's
// state JSON): the particle packs (ParticleFx), the smoke colours (mirv_colors), the smoke's look
// (SmokeAppearance), the world tint (WorldModulation), the sun's tint for "Match sun" (LightFx), World
// effects (WorldWarp) and the tab's "Keep between demos" (EffectsPersistence). Every one has a direct
// getter, so nothing here builds or parses JSON. Main thread.

#include "UiModelFill.h"

#include "../../Config/EffectsPersistence.h"
#include "../../Movie/ParticleFx.h"
#include "../../World/LightFx.h"
#include "../../World/SmokeAppearance.h"
#include "../../World/WorldModulation.h"
#include "../../WorldWarp/WorldWarp.h"

#include <algorithm>

// MirvColors.cpp (AfxHookSource2/MirvColors.h, which also pulls in Windows and Detours): the smoke colour
// as the backend names it, "default", "white", ... or "r g b".
const char* MirvColors_GetSmokeColorName(bool ct);

namespace Filmmaker {
namespace Ui {

namespace {

int ModeOf(FxMode mode) {
	switch (mode) {
	case FxMode::Off: return EffectsModel::FxOff;
	case FxMode::Modern: return EffectsModel::FxModern;
	default: return EffectsModel::FxOn;   // Less and More are legacy names of On
	}
}

} // namespace

void FillEffectsModel(EffectsModel& out) {
	// ---- particle packs
	{
		ParticleFx& fx = ParticleFxRef();
		out.fxOn = fx.Enabled();
		const bool lights = fx.MollyLights() || fx.GrenadeLights(false) || fx.GrenadeLights(true);
		out.fxReady = fx.Installed() && (!lights || fx.MollyLightsReady());
		static_assert((int)EffectsModel::FxCategoryCount == (int)kFxCategoryCount, "category order follows ParticleFx");
		for (int i = 0; i < EffectsModel::FxCategoryCount; ++i) out.fxMode[i] = ModeOf(fx.Mode((FxCategory)i));
		out.moneyShot = fx.MoneyHeadshot();
		out.flashBlind = fx.FlashBlind();
		out.mollyLights = fx.MollyLights();
		out.flashLights = fx.GrenadeLights(true);
		out.heLights = fx.GrenadeLights(false);
	}

	// ---- atmosphere: smoke colour, the smoke's look
	{
		const char* t = MirvColors_GetSmokeColorName(false);
		const char* ct = MirvColors_GetSmokeColorName(true);
		out.smokeT = (t && *t) ? t : "default";
		out.smokeCt = (ct && *ct) ? ct : "default";

		const SmokeAppearance::State s = SmokeAppearance::Snapshot();
		const SmokeAppearance::Parameters& p = s.parameters;
		out.smokeLook = s.enabled;
		out.smokeLookReady = (s.pixelPrograms + s.computePrograms) > 0;
		out.smokeDensity = p.density;
		out.smokeWispy = p.wispy;
		out.smokeNoise = p.noise;
		out.smokeScaleLow = p.scaleLow;
		out.smokeStrengthLow = p.strengthLow;
		out.smokeScaleHigh = p.scaleHigh;
		out.smokeStrengthHigh = p.strengthHigh;
		out.smokeSpeed = p.speed;
		out.smokeBoil = p.boil;
		out.smokeRayStep = p.rayStep;
		out.smokeSpread = p.spread;
		out.smokeVoxelSize = SmokeAppearance::VoxelSize(p);
		out.smokeResolution = p.resolution;
	}

	// ---- atmosphere: world tint (the world category; props and sun/clouds follow it) and the sun's tint
	{
		int r = 255, g = 255, b = 255;
		bool on = false;
		WorldModulation_GetTint(ModCategory::World, &r, &g, &b, &on);
		out.tintOn = on;
		out.tintRgb[0] = r;
		out.tintRgb[1] = g;
		out.tintRgb[2] = b;
		out.tintStrength = WorldModulation_Strength();
		LightFx_GetTint(&out.sunTint[0], &out.sunTint[1], &out.sunTint[2]);
	}

	// ---- world effects
	{
		const WorldWarp::Settings s = WorldWarp_Get();
		EffectsModel::WorldWarp& w = out.warp;
		w.mode = std::clamp((int)s.mode, 0, (int)EffectsModel::WarpModeCount - 1);
		w.on = s.mode != WorldWarp::Mode::Off;
		w.planetScale = s.planetScale;
		w.planetSpin = s.planetSpin;
		w.planetTilt = s.planetTilt;
		w.planetConformal = s.planetConformal;
		w.planetRimSoftness = s.planetRimSoftness;
		w.horizonBend = s.horizonBend;
		w.horizonFlatRadius = s.horizonFlatRadius;
		w.horizonCurve = s.horizonCurve;
		w.waveHeight = s.waveHeight;
		w.waveLength = s.waveLength;
		w.waveSpeed = s.waveSpeed;
		w.waveDirection = s.waveDirection;
		w.waveRadial = s.waveRadial;
		w.waveFlatRadius = s.waveFlatRadius;
		w.foldAngle = s.foldAngle;
		w.foldAxisYaw = s.foldAxisYaw;
		w.foldOffset = s.foldOffset;
		w.foldSoftness = s.foldSoftness;
		w.foldFlipSide = s.foldFlipSide;
		w.useSceneOrigin = s.useSceneOrigin;
		for (int i = 0; i < 3; ++i) w.origin[i] = s.origin[i];
	}

	out.keepEffects = EffectsPersistence_Keep("effects");
}

} // namespace Ui
} // namespace Filmmaker
