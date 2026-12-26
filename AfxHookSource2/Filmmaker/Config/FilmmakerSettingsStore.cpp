#include "FilmmakerSettingsStore.h"

#include "../Filmmaker.h"
#include "EffectsPersistence.h"
#include "../EasterEggs/EasterEggWorld.h"
#include "../Movie/CameraShakeStack.h"
#include "../Movie/HandheldCam.h"
#include "../Movie/RagdollWeapon.h"
#include "../Movie/DeathAnimations.h"
#include "../Movie/NervousSystem.h"
#include "../Movie/MethodActing.h"
#include "../Movie/SmoothView.h"
#include "../Movie/ViewFx.h"
#include "../Movie/WeaponRecoil.h"
#include "../Movie/WeaponBob.h"
#include "../Movie/FirstPersonLegs.h"
#include "../Movie/DemoScrub.h" // DemoScrub_Active: a scrub needs the picture revision every frame
#include "../../ViewModel.h" // CAMERA tab: VIEWMODEL card (per-player vs one universal)
#include "../../MirvCommands.h" // CAMERA tab: shot FOV (`mirv_fov`)
#include "../Input/Keybinds.h"
#include "../Panorama/AimCrosshairHud.h"
#include "../Movie/ParticleFx.h" // a config preset carries the particle effects
#include "../Environment/EnvironmentScene.h" // and the environment
#include "../Movie/GameHudView.h"   // editor.hudView / debugOverlay / scale
#include "../World/LightFx.h"
#include "../World/SmokeAppearance.h"
#include "../Environment/EnvironmentBakedLighting.h"
#include "../World/ShadowFx.h"
#include "../World/BakedShadowFx.h"
#include "../World/DynamicShadowFx.h"
#include "../World/CustomShadowFx.h"
#include "../World/NightMode.h"
#include "../World/AutoExposure.h"
#include "../World/SkyOrient.h"
#include "../World/SunFx.h"
#include "../Platform/AsyncDurableWriter.h"
#include "../Platform/AtomicFile.h"
#include "../Platform/JsonBuilder.h"
#include "../Platform/TextEncoding.h"
#include "../Render/RenderOutput.h" // the render workspace's last output folder
#include "../Render/RenderDoneSound.h" // the chime when a render job ends
#include "../Platform/JsonParser.h"
#include "../../hlaeFolder.h"
#include "../../../Shared/AfxConsole.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

namespace Filmmaker {
namespace {

constexpr unsigned long long kSaveDebounceMs = 500;
// How often the settings are serialised to notice a change.
constexpr unsigned long long kSnapshotMs = 150;

std::map<std::string, std::string> g_ui;
uint64_t g_uiRevision = 1;
// Every module's constructed state, captured before the saved file is read. See
// FilmmakerSettings_ResetGroup. Parsed once into g_defaultRoot so group resets avoid reparsing.
std::string g_defaultSnapshot;
JsonValue g_defaultRoot;
bool g_defaultRootValid = false;
std::string g_savedSnapshot;
std::string g_pendingSnapshot;
uint64_t g_pictureHash = 0;
uint64_t g_savedPictureHash = 0;
uint64_t g_pendingPictureHash = 0;
uint64_t g_savedUiRev = 0;
uint64_t g_pendingUiRev = 0;
unsigned long long g_lastChangeMs = 0;
bool g_loaded = false;
bool g_dirty = false;
bool g_explicitDirty = false;

// ---- quiet-reset window (see FilmmakerSettings_BeginQuietReset) -------------------------------
// 0 = off. While settling we are waiting for the reset's console commands to actually land (they
// go through ExecuteClientCmd, so they are not visible in the very next snapshot); after that
// g_quietSnapshot / hashes hold the post-reset state and the window ends the moment live state
// moves away from it -- that difference can only be the operator editing something, which must be saved.
bool g_quiet = false;
int g_quietSettleFrames = 0;
std::string g_quietSnapshot;
uint64_t g_quietPictureHash = 0;
uint64_t g_quietUiRev = 0;
constexpr int kQuietSettleFrames = 12;

std::wstring SettingsPath() {
	std::wstring path = GetHlaeRoamingAppDataFolderW();
	if (!path.empty() && path.back() != L'\\' && path.back() != L'/')
		path += L'\\';
	path += L"filmmaker_settings.json";
	return path;
}

const JsonValue* Object(const JsonValue& parent, const char* key) {
	const JsonValue* value = parent.Find(key);
	return value && value->type == JsonValue::Type::Object ? value : nullptr;
}

void ReadBool(const JsonValue* object, const char* key, void (*set)(bool)) {
	if (!object) return;
	if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Bool)
		set(value->boolean);
}

void ReadNumber(const JsonValue* object, const char* key, void (*set)(double)) {
	if (!object) return;
	if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Number)
		set(value->number);
}

bool ValidUiToken(const char* text, bool key) {
	if (!text) return false;
	const size_t maxLength = key ? 64 : 80;
	size_t length = 0;
	for (const unsigned char* p = (const unsigned char*)text; *p; ++p) {
		if (++length > maxLength) return false;
		if (key && !(std::isalnum(*p) || *p == '.' || *p == '_' || *p == '-')) return false;
		if (!key && (*p < 0x20 || *p == 0x7f)) return false;
	}
	return length > 0;
}

void WriteViewFx(JsonBuilder& b) {
	ViewFx& fx = ViewFxRef();
	b.Key("viewFx"); b.BeginObject();
	b.DoubleField("weaponSway", fx.WeaponSway().Intensity());
	b.DoubleField("weaponFloatTightness", fx.WeaponFloat().Tightness());
	b.DoubleField("weaponFloatAmount", fx.WeaponFloat().Amount());
	b.DoubleField("deadzoneAim", fx.DeadzoneAim().Intensity());
	b.BoolField("deadzoneCrosshairLock", fx.DeadzoneAim().LockCrosshair());
	b.EndObject();
}

void WriteSmoothView(JsonBuilder& b) {
	SmoothView& sv = SmoothViewRef();
	b.Key("smoothView"); b.BeginObject();
	b.BoolField("enabled", sv.Enabled());
	b.DoubleField("breathX", sv.BreathFreqX());
	b.DoubleField("breathY", sv.BreathFreqY());
	b.DoubleField("standBreath", sv.StandBreathAmp());
	b.DoubleField("walkBreath", sv.WalkBreathAmp());
	b.DoubleField("runBreath", sv.RunBreathAmp());
	b.BoolField("tiltEnabled", sv.TiltEnabled());
	b.DoubleField("tilt", sv.TiltFactor());
	b.DoubleField("tiltSpeed", sv.TiltSmoothSpeed());
	b.BoolField("tiltInvert", sv.TiltInvert());
	b.BoolField("fallingEnabled", sv.FallingEnabled());
	b.BoolField("jumpingEnabled", sv.JumpingEnabled());
	b.BoolField("healthSwayEnabled", sv.HealthSwayEnabled());
	b.EndObject();
}

void WriteHandheld(JsonBuilder& b) {
	HandheldCam& hh = HandheldCamRef();
	b.Key("handheld"); b.BeginObject();
	b.BoolField("enabled", hh.Enabled());
	b.BoolField("viewmodelDecoupled", hh.ViewmodelDecoupled());
	b.BoolField("centerLockEnabled", hh.CenterLockEnabled());
	b.DoubleField("centerLock", hh.CenterLockStrength());
	b.DoubleField("drift", hh.DriftIntensity());
	b.DoubleField("driftDir", hh.DriftDirection());
	b.DoubleField("curve", hh.CurveIntensity());
	b.DoubleField("tilt", hh.TiltIntensity());
	b.DoubleField("regrip", hh.RegripIntensity());
	b.DoubleField("speed", hh.Speed());
	b.DoubleField("variance", hh.Variance());
	b.DoubleField("period", hh.RegripPeriod());
	b.StringField("idleCurve", hh.StateCurveKey(HandheldState::Idle));
	b.StringField("walkCurve", hh.StateCurveKey(HandheldState::Walk));
	b.StringField("runCurve", hh.StateCurveKey(HandheldState::Run));
	b.EndObject();
}


// CAMERA tab, WEAPON BOB card. The per-class multipliers stay console-only and are not saved.
void WriteWeaponBob(JsonBuilder& b) {
	WeaponBob& bob = WeaponBobRef();
	b.Key("weaponBob"); b.BeginObject();
	b.BoolField("enabled", bob.Enabled());
	b.DoubleField("amount", bob.Amount());
	b.DoubleField("sway", bob.Sway());
	b.DoubleField("tilt", bob.Tilt());
	b.DoubleField("lookSway", bob.LookSway());
	b.DoubleField("inertia", bob.Inertia());
	b.DoubleField("idle", bob.Idle());
	b.DoubleField("cameraShare", bob.CameraShare());
	b.DoubleField("stepSync", bob.StepSync());
	b.DoubleField("rate", bob.Rate());
	b.EndObject();
}

void LoadWeaponBob(const JsonValue* object) {
	if (!object) return;
	WeaponBob& bob = WeaponBobRef();
	auto number = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Number)
			setter(value->number);
	};
	number("amount", [&](double v) { bob.SetAmount(v); });
	number("sway", [&](double v) { bob.SetSway(v); });
	number("tilt", [&](double v) { bob.SetTilt(v); });
	number("lookSway", [&](double v) { bob.SetLookSway(v); });
	number("inertia", [&](double v) { bob.SetInertia(v); });
	number("idle", [&](double v) { bob.SetIdle(v); });
	number("cameraShare", [&](double v) { bob.SetCameraShare(v); });
	number("stepSync", [&](double v) { bob.SetStepSync(v); });
	number("rate", [&](double v) { bob.SetRate(v); });
	// Last: the master switch reads as off while Amount is 0.
	if (const JsonValue* on = object->Find("enabled"); on && on->type == JsonValue::Type::Bool) bob.SetEnabled(on->boolean);
}

// CAMERA tab, VIEWMODEL card. Per-field ownership is saved alongside the values: a released
// axis and an axis that merely happens to sit at zero are different states, and only the
// ownership flag distinguishes them. Without it, reopening would silently take over every axis.
void WriteViewmodel(JsonBuilder& b) {
	const ViewmodelState vm = Viewmodel_State();
	b.Key("viewmodel"); b.BeginObject();
	b.BoolField("universal", vm.universal);
	b.DoubleField("offsetX", vm.offsetX);
	b.DoubleField("offsetY", vm.offsetY);
	b.DoubleField("offsetZ", vm.offsetZ);
	b.DoubleField("fov", vm.fov);
	b.BoolField("leftHanded", vm.leftHanded);
	b.BoolField("ownX", vm.ownX);
	b.BoolField("ownY", vm.ownY);
	b.BoolField("ownZ", vm.ownZ);
	b.BoolField("ownFov", vm.ownFov);
	b.BoolField("ownLeftHanded", vm.ownLeftHanded);
	b.BoolField("legs", FirstPersonLegs_Shown());
	b.EndObject();
}

void LoadViewmodel(const JsonValue* object) {
	if (!object) return;
	auto number = [&](const char* key, double fallback) {
		const JsonValue* value = object->Find(key);
		return value && value->type == JsonValue::Type::Number ? value->number : fallback;
	};
	auto boolean = [&](const char* key) {
		const JsonValue* value = object->Find(key);
		return value && value->type == JsonValue::Type::Bool && value->boolean;
	};
	// Assign first, then release what was not owned: Assign is what carries the value, so a
	// field that is saved un-owned still restores its retained number for the slider to show.
	Viewmodel_Assign(ViewmodelField::OffsetX, (float)number("offsetX", 0));
	Viewmodel_Assign(ViewmodelField::OffsetY, (float)number("offsetY", 0));
	Viewmodel_Assign(ViewmodelField::OffsetZ, (float)number("offsetZ", 0));
	Viewmodel_Assign(ViewmodelField::Fov, (float)number("fov", 68));
	Viewmodel_Assign(ViewmodelField::LeftHanded, boolean("leftHanded") ? 1.0f : 0.0f);
	if (!boolean("ownX")) Viewmodel_Release(ViewmodelField::OffsetX);
	if (!boolean("ownY")) Viewmodel_Release(ViewmodelField::OffsetY);
	if (!boolean("ownZ")) Viewmodel_Release(ViewmodelField::OffsetZ);
	if (!boolean("ownFov")) Viewmodel_Release(ViewmodelField::Fov);
	if (!boolean("ownLeftHanded")) Viewmodel_Release(ViewmodelField::LeftHanded);
	Viewmodel_SetUniversal(boolean("universal"));
	// Only a saved "off", or undoing one, writes the game's convar; the default leaves it alone.
	const JsonValue* legsValue = object->Find("legs");
	const bool legs = !(legsValue && legsValue->type == JsonValue::Type::Bool && !legsValue->boolean);
	if (!legs || !FirstPersonLegs_Shown()) FirstPersonLegs_SetShown(legs);
}

void WriteCamFov(JsonBuilder& b) {
	b.BoolField("camFovOn", MirvFov_Enabled());
	b.IntField("camFov", (int64_t)std::lround(MirvFov_Value()));
}

void LoadCamFov(const JsonValue& root) {
	const JsonValue* onVal = root.Find("camFovOn");
	const JsonValue* fovVal = root.Find("camFov");
	if (!onVal && !fovVal) return;
	const bool on = onVal && onVal->type == JsonValue::Type::Bool && onVal->boolean;
	float fov = 90.f;
	if (fovVal && fovVal->type == JsonValue::Type::Number)
		fov = (float)fovVal->number;
	MirvFov_Set(on, fov);
}

void WriteLighting(JsonBuilder& b) {
	bool engineLights, bakedShadows, dynamicShadows;
	Environment::CaptureNativeLighting(engineLights, bakedShadows, dynamicShadows);
	const EasterEggLightingState light = EasterEggLighting_UserState();
	b.Key("lighting"); b.BeginObject();
	b.IntField("lightR", light.r);
	b.IntField("lightG", light.g);
	b.IntField("lightB", light.b);
	b.DoubleField("lightAmount", light.amount);
	b.BoolField("lightUniform", light.uniform);
	b.BoolField("engineLights", engineLights);
	b.DoubleField("sunYaw", light.yaw);
	b.DoubleField("sunPitch", LightFx_SunPitch());
	b.DoubleField("sunGlowSize", SunFx_GlowSize());
	b.DoubleField("skyYaw", SkyOrient_Yaw());
	b.DoubleField("skyPitch", SkyOrient_Pitch());
	b.BoolField("skyMirror", SkyOrient_Mirror());
	b.BoolField("skyMoveSky", SkyOrient_SkyEnabled());
	b.BoolField("skyMoveFog", SkyOrient_FogEnabled());
	b.BoolField("shadows", bakedShadows && dynamicShadows);
	b.BoolField("shaderShadows", CustomShadowFx_Enabled());
	b.DoubleField("shaderShadowStrength", CustomShadowFx_Strength());
	b.DoubleField("shaderShadowStepPixels", CustomShadowFx_StepPixels());
	b.DoubleField("shaderShadowThickness", CustomShadowFx_Thickness());
	b.IntField("shaderShadowSteps", CustomShadowFx_Steps());
	// Keep the two shadow choices independently; the master is only an all-on/off shortcut.
	b.BoolField("bakedShadows", bakedShadows);
	b.BoolField("dynamicShadows", dynamicShadows);
	b.DoubleField("exposure", NightMode_Exposure());
	b.BoolField("exposureAdapt", AutoExposure_Enabled());
	b.DoubleField("exposureSpeed", AutoExposure_Speed());
	b.DoubleField("exposureCompensation", AutoExposure_Compensation());
	b.EndObject();
}

void WriteSmokeAppearance(JsonBuilder& b) {
    const auto state = SmokeAppearance::Snapshot();
    b.Key("smokeAppearance"); b.BeginObject(); b.BoolField("enabled", state.enabled);
    for (const auto& c : SmokeAppearance::Controls) b.DoubleField(c.name, state.parameters.*(c.member));
    b.EndObject();
}
void LoadSmokeAppearance(const JsonValue* object) {
    if (!object) return;
    SmokeAppearance::Parameters p;
    for (const auto& c : SmokeAppearance::Controls) {
        const auto* v = object->Find(c.name);
        if (v && v->type == JsonValue::Type::Number) SmokeAppearance::Set(p, c, static_cast<float>(v->number));
    }
    const auto* on = object->Find("enabled");
    SmokeAppearance::Configure(on && on->type == JsonValue::Type::Bool && on->boolean, p);
}

const std::string& CachedRenderOutputFolderUtf8() {
	static std::wstring s_lastWide;
	static std::string s_lastUtf8;
	const std::wstring& cur = RenderOutputSettingsRef().folder;
	if (cur != s_lastWide) {
		s_lastWide = cur;
		s_lastUtf8 = WideToUtf8(cur);
	}
	return s_lastUtf8;
}

// Writes every persistent setting EXCEPT the UI disclosure map. Shared by both ComputePictureHash()
// (zero-allocation HashOnly mode) and BuildSnapshot() (JSON text) so the two can never drift.
void WritePictureFields(JsonBuilder& b) {
	b.IntField("version", 1);
	WriteViewFx(b);
	WriteSmoothView(b);
	WriteHandheld(b);
	// Weapon Recoil and Weapon Bob persist like the rest of the CAMERA tab (they used to be
	// session-only, and a restart silently dropped them).
	WeaponRecoilRef().WriteState(b);
	WeaponRecoilRef().WritePresets(b);
	WriteWeaponBob(b);
	WriteViewmodel(b);
	WriteCamFov(b);
	WriteLighting(b);
	WriteSmokeAppearance(b);
	// The render workspace opens on the last output folder used instead of asking every session.
	b.StringField("renderOutputFolder", CachedRenderOutputFolderUtf8());
	b.BoolField("renderDoneSound", RenderDoneSound_Enabled());
	b.IntField("renderDoneSoundVolume", RenderDoneSound_Volume());
	b.BoolField("fisheye", Fisheye_Enabled());
	b.BoolField("trueAimCrosshair", AimCrosshairHudRef().Enabled());
	b.BoolField("deathAnimOn", DeathAnimations_Enabled());
	b.DoubleField("deathAnimSource", DeathAnimations_Source());
	b.DoubleField("deathAnimBlendIn", DeathAnimations_BlendIn());
	b.DoubleField("deathAnimStrength", DeathAnimations_Strength());
	b.DoubleField("deathAnimImpact", DeathAnimations_Impact());
	b.DoubleField("deathAnimBlendOut", DeathAnimations_BlendOut());
	b.BoolField("deathAnimWalls", DeathAnimations_Walls());
	b.BoolField("deathAnimSolid", DeathAnimations_Solid());
	b.Key("deathAnimPlayers"); b.BeginObject();
	for (const auto& kv : DeathAnimations_PlayerClips())
		b.StringField(kv.first.c_str(), kv.second);
	b.EndObject();
	b.BoolField("nervousOn", NervousSystem_Enabled());
	b.DoubleField("nervousStrength", NervousSystem_Strength());
	b.DoubleField("nervousDuration", NervousSystem_Duration());
	b.BoolField("nervousReach", NervousSystem_Reach());
	b.BoolField("nervousBreath", NervousSystem_Breath());
	b.BoolField("nervousWrithe", NervousSystem_Writhe());
	b.BoolField("nervousTwitch", NervousSystem_Twitch());
	b.DoubleField("nervousBlendIn", NervousSystem_BlendIn());
	b.DoubleField("nervousBlendOut", NervousSystem_BlendOut());
	b.BoolField("nervousRollOver", NervousSystem_RollOver());
	b.BoolField("ragdollKeepWeapon", RagdollWeapon_KeepEnabled());
	b.BoolField("ragdollDeathFire", RagdollWeapon_FireEnabled());
	b.DoubleField("ragdollFireChance", RagdollWeapon_FireChance());
	b.DoubleField("ragdollFireDurationMs", RagdollWeapon_FireDurationMs());
	b.DoubleField("ragdollHoldDurationMs", RagdollWeapon_HoldDurationMs());
	b.BoolField("actingOn", MethodActing_Enabled());
	b.BoolField("actingBlink", MethodActing_BlinkEnabled());
	b.BoolField("actingGaze", MethodActing_GazeEnabled());
	b.BoolField("actingDeathEyes", MethodActing_DeathEyesEnabled());
	b.DoubleField("actingSquintLevel", MethodActing_SquintLevel());
	b.DoubleField("actingHoldMs", MethodActing_HoldMs());
	b.DoubleField("actingAttackMs", MethodActing_AttackMs());
	b.DoubleField("actingReleaseMs", MethodActing_ReleaseMs());
	b.DoubleField("actingBlinkSec", MethodActing_BlinkIntervalSec());
	b.DoubleField("actingDoubleBlink", MethodActing_DoubleBlinkChance());
	b.BoolField("actingSettleEyes", MethodActing_SettleEyes());
	b.BoolField("keepCameraAcrossDemos", EffectsPersistence_Keep("camera"));
	b.BoolField("keepEffectsAcrossDemos", EffectsPersistence_Keep("effects"));
	b.BoolField("keepRagdollsAcrossDemos", EffectsPersistence_Keep("ragdolls"));
	b.Key("editor"); b.BeginObject();
	b.BoolField("scale", GameHudView_ScaledPreview());
	b.StringField("hudView", GameHudView_SettingName(GameHudView_User()));
	b.BoolField("debugOverlay", GameHudView_DebugOverlay());
	b.EndObject();
}

uint64_t ComputePictureHash() {
	JsonBuilder b(JsonBuilder::Mode::HashOnly);
	b.BeginObject();
	WritePictureFields(b);
	b.EndObject();
	return b.Hash();
}

std::string BuildSnapshot() {
	JsonBuilder b;
	b.Reserve(4096);
	b.BeginObject();
	WritePictureFields(b);
	b.Key("ui"); b.BeginObject();
	for (const auto& entry : g_ui)
		b.StringField(entry.first.c_str(), entry.second);
	b.EndObject();
	b.EndObject();
	return b.Str();
}

void EnqueueSaveSnapshot(std::string snapshot) {
	AsyncDurableWriter_Enqueue(SettingsPath(), std::move(snapshot), /*createParentDirs=*/true);
}

void LoadViewFx(const JsonValue* object) {
	if (!object) return;
	ViewFx& fx = ViewFxRef();
	auto number = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Number)
			setter(value->number);
	};
	auto boolean = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Bool)
			setter(value->boolean);
	};
	number("weaponSway", [&](double v) { fx.WeaponSway().SetIntensity(v); });
	number("weaponFloatTightness", [&](double v) { fx.WeaponFloat().SetTightness(v); });
	number("weaponFloatAmount", [&](double v) { fx.WeaponFloat().SetAmount(v); });
	number("deadzoneAim", [&](double v) { fx.DeadzoneAim().SetIntensity(v); });
	boolean("deadzoneCrosshairLock", [&](bool v) { fx.DeadzoneAim().SetLockCrosshair(v); });
}

void LoadSmoothView(const JsonValue* object) {
	if (!object) return;
	SmoothView& sv = SmoothViewRef();
	auto number = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Number)
			setter(value->number);
	};
	auto boolean = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Bool)
			setter(value->boolean);
	};
	number("breathX", [&](double v) { sv.SetBreathFreqX(v); });
	number("breathY", [&](double v) { sv.SetBreathFreqY(v); });
	number("standBreath", [&](double v) { sv.SetStandBreathAmp(v); });
	number("walkBreath", [&](double v) { sv.SetWalkBreathAmp(v); });
	number("runBreath", [&](double v) { sv.SetRunBreathAmp(v); });
	boolean("tiltEnabled", [&](bool v) { sv.SetTiltEnabled(v); });
	number("tilt", [&](double v) { sv.SetTiltFactor(v); });
	number("tiltSpeed", [&](double v) { sv.SetTiltSmoothSpeed(v); });
	boolean("tiltInvert", [&](bool v) { sv.SetTiltInvert(v); });
	boolean("fallingEnabled", [&](bool v) { sv.SetFallingEnabled(v); });
	boolean("jumpingEnabled", [&](bool v) { sv.SetJumpingEnabled(v); });
	boolean("healthSwayEnabled", [&](bool v) { sv.SetHealthSwayEnabled(v); });
	boolean("enabled", [&](bool v) { sv.SetEnabled(v); });
}

void LoadHandheld(const JsonValue* object) {
	if (!object) return;
	HandheldCam& hh = HandheldCamRef();
	auto number = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Number)
			setter(value->number);
	};
	number("drift", [&](double v) { hh.SetDriftIntensity(v); });
	number("driftDir", [&](double v) { hh.SetDriftDirection(v); });
	number("curve", [&](double v) { hh.SetCurveIntensity(v); });
	number("tilt", [&](double v) { hh.SetTiltIntensity(v); });
	number("regrip", [&](double v) { hh.SetRegripIntensity(v); });
	number("speed", [&](double v) { hh.SetSpeed(v); });
	number("variance", [&](double v) { hh.SetVariance(v); });
	number("period", [&](double v) { hh.SetRegripPeriod(v); });
	number("centerLock", [&](double v) { hh.SetCenterLockStrength(v); });
	struct CurveSetting {
		const char* key;
		HandheldState state;
	};
	const CurveSetting curves[] = {
		{ "idleCurve", HandheldState::Idle },
		{ "walkCurve", HandheldState::Walk },
		{ "runCurve", HandheldState::Run },
	};
	for (const CurveSetting& item : curves) {
		if (const JsonValue* value = object->Find(item.key); value && value->type == JsonValue::Type::String)
			hh.SetStateCurve(item.state, value->str.c_str());
	}
	if (const JsonValue* value = object->Find("viewmodelDecoupled"); value && value->type == JsonValue::Type::Bool)
		hh.SetViewmodelDecoupled(value->boolean);
	if (const JsonValue* value = object->Find("centerLockEnabled"); value && value->type == JsonValue::Type::Bool)
		hh.SetCenterLockEnabled(value->boolean);
	if (const JsonValue* value = object->Find("enabled"); value && value->type == JsonValue::Type::Bool)
		hh.SetEnabled(value->boolean);
}


void LoadLighting(const JsonValue* object) {
	if (!object) return;
	int r = 255, g = 255, b = 255;
	bool hasR = false, hasG = false, hasB = false;
	auto number = [&](const char* key, auto setter) {
		if (const JsonValue* value = object->Find(key); value && value->type == JsonValue::Type::Number)
			setter(value->number);
	};
	if (const JsonValue* value = object->Find("lightR"); value && value->type == JsonValue::Type::Number) {
		r = (int)value->number; hasR = true;
	}
	if (const JsonValue* value = object->Find("lightG"); value && value->type == JsonValue::Type::Number) {
		g = (int)value->number; hasG = true;
	}
	if (const JsonValue* value = object->Find("lightB"); value && value->type == JsonValue::Type::Number) {
		b = (int)value->number; hasB = true;
	}
	if (hasR || hasG || hasB) LightFx_SetTint(r, g, b);
	number("lightAmount", [](double v) { LightFx_SetAmount((float)v); });
	if (const JsonValue* value = object->Find("lightUniform"); value && value->type == JsonValue::Type::Bool)
		LightFx_SetUniform(value->boolean);
    if(const JsonValue* value=object->Find("engineLights");value&&value->type==JsonValue::Type::Bool)
        LightFx_SetSceneLightsEnabled(value->boolean);
	number("sunYaw", [](double v) { LightFx_SetSunYaw((float)v); });
	number("sunPitch", [](double v) { LightFx_SetSunPitch((float)v); });
	number("sunGlowSize", [](double v) { SunFx_SetGlowSize((float)v); });
	number("skyYaw", [](double v) { SkyOrient_SetYaw((float)v); });
	number("skyPitch", [](double v) { SkyOrient_SetPitch((float)v); });
	if (const JsonValue* value = object->Find("skyMirror"); value && value->type == JsonValue::Type::Bool)
		SkyOrient_SetMirror(value->boolean);
	if (const JsonValue* value = object->Find("skyMoveSky"); value && value->type == JsonValue::Type::Bool)
		SkyOrient_SetSkyEnabled(value->boolean);
	if (const JsonValue* value = object->Find("skyMoveFog"); value && value->type == JsonValue::Type::Bool)
		SkyOrient_SetFogEnabled(value->boolean);
	if (const JsonValue* value = object->Find("shadows"); value && value->type == JsonValue::Type::Bool) {
		ShadowFx_SetEnabled(value->boolean);
	}
	{
		// Split values take precedence over the compatibility master value.
		if (const JsonValue* value = object->Find("bakedShadows"); value && value->type == JsonValue::Type::Bool)
			BakedShadowFx_SetEnabled(value->boolean);
		if (const JsonValue* value = object->Find("dynamicShadows"); value && value->type == JsonValue::Type::Bool)
			DynamicShadowFx_SetEnabled(value->boolean);
	}
	if (const JsonValue* value = object->Find("shaderShadows"); value && value->type == JsonValue::Type::Bool)
		CustomShadowFx_SetEnabled(value->boolean);
	number("shaderShadowStrength", [](double v) { CustomShadowFx_SetStrength((float)v); });
	number("shaderShadowStepPixels", [](double v) { CustomShadowFx_SetStepPixels((float)v); });
	number("shaderShadowThickness", [](double v) { CustomShadowFx_SetThickness((float)v); });
	number("shaderShadowSteps", [](double v) { CustomShadowFx_SetSteps((int)v); });
	number("exposure", [](double v) { NightMode_SetExposure((float)v); });
	if (const JsonValue* value = object->Find("exposureAdapt"); value && value->type == JsonValue::Type::Bool)
		AutoExposure_SetEnabled(value->boolean);
	number("exposureSpeed", [](double v) { AutoExposure_SetSpeed((float)v); });
	number("exposureCompensation", [](double v) { AutoExposure_SetCompensation((float)v); });
}

} // namespace

// The settings file, parsed. False when there is none or it is not a JSON object.
static bool ReadSettingsFile(JsonValue& root) {
	std::ifstream file{ std::filesystem::path(SettingsPath()) };
	if (!file.is_open()) return false;
	std::stringstream buffer;
	buffer << file.rdbuf();
	return JsonParse(buffer.str(), root) && root.type == JsonValue::Type::Object;
}

// Puts a parsed settings file (or the defaults snapshot, which has the same shape) into the
// modules. The UI keys are replaced, not merged.
static void ApplySettingsRoot(const JsonValue& root) {
	g_ui.clear();
	LoadViewFx(Object(root, "viewFx"));
	LoadSmoothView(Object(root, "smoothView"));
	const JsonValue* handheld = Object(root, "handheld");
	LoadHandheld(handheld);
	WeaponRecoilRef().LoadPresets(root.Find("weaponRecoilPresets"));
	WeaponRecoilRef().LoadState(Object(root, "weaponRecoil"));
	LoadWeaponBob(Object(root, "weaponBob"));
	LoadViewmodel(Object(root, "viewmodel"));
	LoadCamFov(root);
	LoadLighting(Object(root, "lighting"));
	LoadSmokeAppearance(Object(root, "smokeAppearance"));
	// Empty never overwrites: a settings reset must not forget where renders go.
	if (const JsonValue* folder = root.Find("renderOutputFolder");
		folder && folder->type == JsonValue::Type::String && !folder->str.empty())
		RenderOutputSettingsRef().folder = Utf8ToWide(folder->str);
	ReadBool(&root, "renderDoneSound", RenderDoneSound_SetEnabled);
	ReadNumber(&root, "renderDoneSoundVolume", [](double v) { RenderDoneSound_SetVolume((int)std::lround(v)); });
	// Migrate the old stack-wide "shake survives" value into Handheld only. The new control
	// uses the inverse meaning: 100 is fully centred. Legacy 100 meant no lock, so leave the
	// new opt-in default alone in that case.
	if (!handheld || !handheld->Find("centerLockEnabled")) {
		if (const JsonValue* legacy = root.Find("shakeMovesAim");
			legacy && legacy->type == JsonValue::Type::Number && legacy->number < 100.0) {
			HandheldCamRef().SetCenterLockEnabled(true);
			HandheldCamRef().SetCenterLockStrength(100.0 - legacy->number);
		}
	}
	ReadBool(&root, "fisheye", Fisheye_SetEnabled);
	ReadBool(&root, "trueAimCrosshair", [](bool v) { AimCrosshairHudRef().SetEnabled(v); });

	ReadBool(&root, "deathAnimOn", DeathAnimations_SetEnabled);
	ReadNumber(&root, "deathAnimSource", [](double v) { DeathAnimations_SetSource((int)v); });
	ReadNumber(&root, "deathAnimBlendIn", DeathAnimations_SetBlendIn);
	ReadNumber(&root, "deathAnimStrength", DeathAnimations_SetStrength);
	ReadNumber(&root, "deathAnimImpact", DeathAnimations_SetImpact);
	ReadNumber(&root, "deathAnimBlendOut", DeathAnimations_SetBlendOut);
	ReadBool(&root, "deathAnimWalls", DeathAnimations_SetWalls);
	ReadBool(&root, "deathAnimSolid", DeathAnimations_SetSolid);
	if (const JsonValue* players = Object(root, "deathAnimPlayers"))
		for (const auto& kv : players->obj)
			if (kv.second.type == JsonValue::Type::String) DeathAnimations_SetPlayerClip(kv.first, kv.second.str);
	ReadBool(&root, "nervousOn", NervousSystem_SetEnabled);
	ReadNumber(&root, "nervousStrength", NervousSystem_SetStrength);
	ReadNumber(&root, "nervousDuration", NervousSystem_SetDuration);
	ReadBool(&root, "nervousReach", NervousSystem_SetReach);
	ReadBool(&root, "nervousBreath", NervousSystem_SetBreath);
	ReadBool(&root, "nervousWrithe", NervousSystem_SetWrithe);
	ReadBool(&root, "nervousTwitch", NervousSystem_SetTwitch);
	ReadNumber(&root, "nervousBlendIn", NervousSystem_SetBlendIn);
	ReadNumber(&root, "nervousBlendOut", NervousSystem_SetBlendOut);
	ReadBool(&root, "nervousRollOver", NervousSystem_SetRollOver);
	ReadBool(&root, "ragdollKeepWeapon", RagdollWeapon_SetKeepEnabled);
	ReadBool(&root, "ragdollDeathFire", RagdollWeapon_SetFireEnabled);
	ReadNumber(&root, "ragdollHoldDurationMs", RagdollWeapon_SetHoldDurationMs);
	ReadNumber(&root, "ragdollFireDurationMs", RagdollWeapon_SetFireDurationMs);
	ReadNumber(&root, "ragdollFireChance", RagdollWeapon_SetFireChance);
	ReadBool(&root, "actingOn", MethodActing_SetEnabled);
	ReadBool(&root, "actingBlink", MethodActing_SetBlinkEnabled);
	ReadBool(&root, "actingGaze", MethodActing_SetGazeEnabled);
	ReadBool(&root, "actingDeathEyes", MethodActing_SetDeathEyesEnabled);
	ReadNumber(&root, "actingSquintLevel", MethodActing_SetSquintLevel);
	ReadNumber(&root, "actingHoldMs", [](double v) { MethodActing_SetHoldMs(v == 250.0 ? 900.0 : v); });
	ReadNumber(&root, "actingAttackMs", MethodActing_SetAttackMs);
	ReadNumber(&root, "actingReleaseMs", [](double v) { MethodActing_SetReleaseMs(v == 350.0 ? 450.0 : v); });
	ReadNumber(&root, "actingBlinkSec", MethodActing_SetBlinkIntervalSec);
	ReadNumber(&root, "actingDoubleBlink", MethodActing_SetDoubleBlinkChance);
	ReadBool(&root, "actingSettleEyes", MethodActing_SetSettleEyes);
	// `effectsKeepAcrossDemos` was the single flag this shipped with; read it first so an existing
	// settings file keeps its answer, then let the per-tab keys override.
	ReadBool(&root, "effectsKeepAcrossDemos", [](bool v) { EffectsPersistence_SetKeep("effects", v); });
	ReadBool(&root, "keepCameraAcrossDemos", [](bool v) { EffectsPersistence_SetKeep("camera", v); });
	ReadBool(&root, "keepEffectsAcrossDemos", [](bool v) { EffectsPersistence_SetKeep("effects", v); });
	ReadBool(&root, "keepRagdollsAcrossDemos", [](bool v) { EffectsPersistence_SetKeep("ragdolls", v); });

	if (const JsonValue* editor = Object(root, "editor")) {
		if (const JsonValue* value = editor->Find("scale"); value && value->type == JsonValue::Type::Bool)
			GameHudView_SetScaledPreview(value->boolean);
		if (const JsonValue* value = editor->Find("hudView"); value && value->type == JsonValue::Type::String)
			GameHudView_Set(GameHudView_FromSettingName(value->str.c_str()));
		if (const JsonValue* value = editor->Find("debugOverlay"); value && value->type == JsonValue::Type::Bool)
			GameHudView_SetDebugOverlay(value->boolean);
	}
	if (const JsonValue* ui = Object(root, "ui")) {
		for (const auto& entry : ui->obj) {
			if (ValidUiToken(entry.first.c_str(), true) && entry.second.type == JsonValue::Type::String
				&& ValidUiToken(entry.second.str.c_str(), false))
				g_ui[entry.first] = entry.second.str;
		}
	}
    if(g_ui.find("config.environment.tab")==g_ui.end() && g_ui["config.tab"]=="effects") {
        const std::string legacy=g_ui["config.fx.tab"];
        if(legacy=="lighting" || legacy=="atmos" || legacy=="weather") {
            g_ui["config.tab"]="environment";
            g_ui["config.environment.tab"]=legacy=="atmos"?"atmosphere":legacy=="weather"?"sky":"lighting";
        }
    }
	++g_uiRevision;
	Keybinds_MarkSettingsDirty();
}

void FilmmakerSettings_Load() {
	if (g_loaded) return;
	g_loaded = true;
	// FIRST, before anything can overwrite them: the modules are still at their construction
	// defaults on this line, and this is the only moment that is true. Everything "reset to
	// defaults" ever means is replayed from here.
	g_defaultSnapshot = BuildSnapshot();
	g_defaultRootValid = JsonParse(g_defaultSnapshot, g_defaultRoot) && g_defaultRoot.type == JsonValue::Type::Object;
	JsonValue root;
	if (ReadSettingsFile(root)) ApplySettingsRoot(root);
	g_savedSnapshot = BuildSnapshot();
	g_pendingSnapshot = g_savedSnapshot;
	g_pictureHash = ComputePictureHash();
	g_savedPictureHash = g_pictureHash;
	g_pendingPictureHash = g_pictureHash;
	g_savedUiRev = g_uiRevision;
	g_pendingUiRev = g_uiRevision;
}

static uint64_t g_pictureRevision = 1;

uint64_t FilmmakerSettings_PictureRevision() { return g_pictureRevision; }
uint64_t FilmmakerSettings_UiRevision() { return g_uiRevision; }
const std::map<std::string, std::string>& FilmmakerSettings_UiMap() { return g_ui; }
void FilmmakerSettings_MarkDirty() { g_explicitDirty = true; }

void FilmmakerSettings_RunFrame() {
	if (!g_loaded) return;
	const unsigned long long now = GetTickCount64();
	// Fast zero-allocation state fingerprint every 150 ms (and every frame while scrubbing or
	// settling a quiet reset). Full JSON serialization runs ONLY when the 500 ms save debounce fires.
	static unsigned long long s_builtMs = 0;
	const bool uiChanged = (g_uiRevision != g_pendingUiRev);
	const bool shouldPoll = g_explicitDirty || uiChanged || DemoScrub_Active()
		|| (g_quiet && g_quietSettleFrames > 0) || (now - s_builtMs >= kSnapshotMs);
	if (shouldPoll) {
		s_builtMs = now;
		g_explicitDirty = false;
		const uint64_t picHash = ComputePictureHash();
		if (picHash != g_pictureHash) {
			g_pictureHash = picHash;
			++g_pictureRevision;
		}
		if (g_quiet) {
			if (g_quietSettleFrames > 0) {
				// The reset commands are still draining out of the engine's command queue.
				if (--g_quietSettleFrames == 0) {
					g_quietPictureHash = picHash;
					g_quietUiRev = g_uiRevision;
					g_quietSnapshot = BuildSnapshot();
				}
				g_pendingPictureHash = picHash;
				g_pendingUiRev = g_uiRevision;
				return;
			}
			if (picHash == g_quietPictureHash && g_uiRevision == g_quietUiRev) {
				// Still exactly what the reset produced: hold the file as it was.
				return;
			}
			// Confirm against the text snapshot before lifting the quiet hold.
			const std::string snapshot = BuildSnapshot();
			if (snapshot == g_quietSnapshot) {
				g_quietPictureHash = picHash;
				g_quietUiRev = g_uiRevision;
				return;
			}
			// The operator has moved something. Resume normal autosave from here.
			g_quiet = false;
			g_quietSnapshot.clear();
		}
		if (picHash != g_pendingPictureHash || g_uiRevision != g_pendingUiRev) {
			g_pendingPictureHash = picHash;
			g_pendingUiRev = g_uiRevision;
			g_lastChangeMs = now;
			g_dirty = true;
		}
	}
	if (g_dirty && !g_quiet && now - g_lastChangeMs >= kSaveDebounceMs) {
		const std::string snapshot = BuildSnapshot();
		if (snapshot != g_savedSnapshot) {
			g_savedSnapshot = snapshot;
			EnqueueSaveSnapshot(snapshot);
		}
		g_pendingSnapshot = g_savedSnapshot;
		g_savedPictureHash = g_pendingPictureHash;
		g_savedUiRev = g_pendingUiRev;
		g_dirty = false;
	}
}

void FilmmakerSettings_BeginQuietReset() {
	if (!g_loaded) return;
	g_quiet = true;
	g_quietSettleFrames = kQuietSettleFrames;
	g_quietSnapshot.clear();
	g_quietPictureHash = 0;
	g_quietUiRev = 0;
	g_dirty = false;                 // drop anything the reset itself already marked
	g_pendingSnapshot = g_savedSnapshot;
	g_pendingPictureHash = g_savedPictureHash;
	g_pendingUiRev = g_savedUiRev;
}

void FilmmakerSettings_AcceptCurrent() {
    g_quiet = false; g_quietSnapshot.clear();
    FilmmakerSettings_Flush();
}

void FilmmakerSettings_Flush() {
	if (!g_loaded) {
		AsyncDurableWriter_Flush(500);
		return;
	}
	// Shutdown runs through here. Flushing inside a quiet window would write the level-local reset
	// to disk on exit -- the exact loss the window exists to prevent. `settings save` clears the
	// window first, so an explicit save still saves whatever is on screen.
	// An edit inside the window that RunFrame has not sampled yet ends it here.
	if (g_quiet && g_quietSettleFrames == 0 && BuildSnapshot() != g_quietSnapshot) {
		g_quiet = false;
		g_quietSnapshot.clear();
	}
	if (g_quiet) {
		g_dirty = false;
		// Still drain other queued stores (demo organizer, folders, hidden demos) without writing settings.json.
		AsyncDurableWriter_Flush(500);
		return;
	}
	const std::string snapshot = BuildSnapshot();
	g_pendingSnapshot = snapshot;
	if (snapshot != g_savedSnapshot) {
		g_savedSnapshot = snapshot;
		EnqueueSaveSnapshot(snapshot);
	}
	g_pictureHash = ComputePictureHash();
	g_savedPictureHash = g_pictureHash;
	g_pendingPictureHash = g_pictureHash;
	g_savedUiRev = g_uiRevision;
	g_pendingUiRev = g_uiRevision;
	g_dirty = false;
	// Drain queued durable writes within the bounded shutdown budget (<= 500 ms).
	AsyncDurableWriter_Flush(500);
}

bool FilmmakerSettings_UiBool(const char* key, bool fallback) {
	auto it = g_ui.find(key ? key : "");
	if (it == g_ui.end()) return fallback;
	return it->second == "1" || it->second == "true" || it->second == "on";
}

std::string FilmmakerSettings_UiString(const char* key, const char* fallback) {
	auto it = g_ui.find(key ? key : "");
	return it == g_ui.end() ? std::string(fallback ? fallback : "") : it->second;
}

bool FilmmakerSettings_ResetGroup(const char* group) {
	if (!group || !*group || !g_defaultRootValid) return false;

	const JsonValue& root = g_defaultRoot;

	const bool all = (0 == _stricmp(group, "all"));
	bool matched = all;

	// Deliberately the SAME Load* functions the saved file goes through. A reset that walked its
	// own list of setters would be a second description of every setting, free to fall behind the
	// first one; this cannot.
	if (all || 0 == _stricmp(group, "viewFx")) { LoadViewFx(Object(root, "viewFx")); matched = true; }
	if (all || 0 == _stricmp(group, "smoothView")) { LoadSmoothView(Object(root, "smoothView")); matched = true; }
	if (all || 0 == _stricmp(group, "handheld")) { LoadHandheld(Object(root, "handheld")); matched = true; }
	if (all || 0 == _stricmp(group, "viewmodel")) { LoadViewmodel(Object(root, "viewmodel")); matched = true; }
	if (all || 0 == _stricmp(group, "weaponBob")) { LoadWeaponBob(Object(root, "weaponBob")); matched = true; }
	if (all || 0 == _stricmp(group, "weaponRecoil")) { WeaponRecoilRef().LoadState(Object(root, "weaponRecoil")); matched = true; }
	if (all || 0 == _stricmp(group, "camFov")) { LoadCamFov(root); matched = true; }
	if (all || 0 == _stricmp(group, "smokeAppearance")) { LoadSmokeAppearance(Object(root, "smokeAppearance")); matched = true; }
	if (all || 0 == _stricmp(group, "lighting")) { LoadLighting(Object(root, "lighting")); matched = true; }
	if (all || 0 == _stricmp(group, "flags")) {
		ReadBool(&root, "fisheye", Fisheye_SetEnabled);
		ReadBool(&root, "trueAimCrosshair", [](bool v) { AimCrosshairHudRef().SetEnabled(v); });

		ReadBool(&root, "deathAnimOn", DeathAnimations_SetEnabled);
		ReadNumber(&root, "deathAnimSource", [](double v) { DeathAnimations_SetSource((int)v); });
		ReadNumber(&root, "deathAnimBlendIn", DeathAnimations_SetBlendIn);
		ReadNumber(&root, "deathAnimStrength", DeathAnimations_SetStrength);
		ReadNumber(&root, "deathAnimImpact", DeathAnimations_SetImpact);
		ReadNumber(&root, "deathAnimBlendOut", DeathAnimations_SetBlendOut);
		ReadBool(&root, "deathAnimWalls", DeathAnimations_SetWalls);
		ReadBool(&root, "deathAnimSolid", DeathAnimations_SetSolid);
		if (const JsonValue* players = Object(root, "deathAnimPlayers"))
			for (const auto& kv : players->obj)
				if (kv.second.type == JsonValue::Type::String) DeathAnimations_SetPlayerClip(kv.first, kv.second.str);
		ReadBool(&root, "nervousOn", NervousSystem_SetEnabled);
		ReadNumber(&root, "nervousStrength", NervousSystem_SetStrength);
		ReadNumber(&root, "nervousDuration", NervousSystem_SetDuration);
		ReadBool(&root, "nervousReach", NervousSystem_SetReach);
		ReadBool(&root, "nervousBreath", NervousSystem_SetBreath);
		ReadBool(&root, "nervousWrithe", NervousSystem_SetWrithe);
		ReadBool(&root, "nervousTwitch", NervousSystem_SetTwitch);
		ReadNumber(&root, "nervousBlendIn", NervousSystem_SetBlendIn);
		ReadNumber(&root, "nervousBlendOut", NervousSystem_SetBlendOut);
		ReadBool(&root, "nervousRollOver", NervousSystem_SetRollOver);
		ReadBool(&root, "ragdollKeepWeapon", RagdollWeapon_SetKeepEnabled);
		ReadBool(&root, "ragdollDeathFire", RagdollWeapon_SetFireEnabled);
		ReadNumber(&root, "ragdollHoldDurationMs", RagdollWeapon_SetHoldDurationMs);
		ReadNumber(&root, "ragdollFireDurationMs", RagdollWeapon_SetFireDurationMs);
		ReadNumber(&root, "ragdollFireChance", RagdollWeapon_SetFireChance);
	ReadBool(&root, "actingOn", MethodActing_SetEnabled);
	ReadBool(&root, "actingBlink", MethodActing_SetBlinkEnabled);
	ReadBool(&root, "actingGaze", MethodActing_SetGazeEnabled);
	ReadBool(&root, "actingDeathEyes", MethodActing_SetDeathEyesEnabled);
	ReadNumber(&root, "actingSquintLevel", MethodActing_SetSquintLevel);
	ReadNumber(&root, "actingHoldMs", [](double v) { MethodActing_SetHoldMs(v == 250.0 ? 900.0 : v); });
	ReadNumber(&root, "actingAttackMs", MethodActing_SetAttackMs);
	ReadNumber(&root, "actingReleaseMs", [](double v) { MethodActing_SetReleaseMs(v == 350.0 ? 450.0 : v); });
	ReadNumber(&root, "actingBlinkSec", MethodActing_SetBlinkIntervalSec);
	ReadNumber(&root, "actingDoubleBlink", MethodActing_SetDoubleBlinkChance);
	ReadBool(&root, "actingSettleEyes", MethodActing_SetSettleEyes);
		matched = true;
	}
	return matched;
}

void FilmmakerSettings_AppendUiJson(std::ostringstream& o) {
	o << ",\"ui\":{";
	bool first = true;
	for (const auto& entry : g_ui) {
		if (!first) o << ",";
		first = false;
		o << "\"" << entry.first << "\":\"";
		// Keys are already restricted to [alnum . _ -] by ValidUiToken, but VALUES only exclude
		// control characters -- a quote or a backslash would otherwise break the whole snapshot,
		// and the panel's JSON.parse failing takes the entire HUD script down with it.
		for (char c : entry.second) {
			if (c == '"' || c == '\\') o << '\\';
			o << c;
		}
		o << "\"";
	}
	o << "}";
}

void FilmmakerSettings_SetUi(const char* key, const char* value) {
	if (!ValidUiToken(key, true) || !ValidUiToken(value, false)) return;
	auto& slot = g_ui[key];
	if (slot == value) return;
	slot = value;
	++g_uiRevision;
	Keybinds_MarkSettingsDirty();
	g_dirty = true;
	g_lastChangeMs = GetTickCount64();
}

// ---- CONFIG PRESETS ------------------------------------------------------------------------------
// Everything set in CONFIG under a name, to load back with one click (the PRESETS chip in the
// panel's header). A preset is a folder under %APPDATA%\HLAE\source_mvm\config_presets holding
// what each owner saves: settings.json (this store: camera, effects, ragdolls), effects.json (the
// particle effects, ParticleFxSettings.cpp) and environment.json (the environment scene). The
// panel's own layout (which tab, which card is open), where renders go and the Bots tab's takes
// are not part of it.
namespace {
std::string g_preset;              // the one last saved or loaded
std::vector<std::string> g_presets; // the folder, read once and again after every save or delete
bool g_presetsRead = false;

std::filesystem::path PresetFolder() {
	return std::filesystem::path(GetHlaeRoamingAppDataFolderW()) / L"source_mvm" / L"config_presets";
}
bool ValidPresetName(const std::string& name) {
	if (name.empty() || name.size() > 48 || name.front() == ' ' || name.back() == ' ') return false;
	for (unsigned char c : name)
		if (!std::isalnum(c) && c != ' ' && c != '-' && c != '_') return false;
	return true;
}
void ReadPresets() {
	g_presets.clear();
	g_presetsRead = true;
	std::error_code ec;
	for (const auto& entry : std::filesystem::directory_iterator(PresetFolder(), ec)) {
		if (!entry.is_directory(ec) || !std::filesystem::exists(entry.path() / L"settings.json", ec)) continue;
		// Not path::string(): it throws on a folder renamed to letters outside the system code page.
		const std::string name = WideToUtf8(entry.path().filename().wstring());
		if (ValidPresetName(name)) g_presets.push_back(name);
	}
	std::sort(g_presets.begin(), g_presets.end(), [](const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) < 0; });
}
bool WriteText(const std::filesystem::path& path, const std::string& text) {
	std::error_code ec;
	std::filesystem::create_directories(path.parent_path(), ec);
	return WriteFileAtomic(path.wstring(), text) == ERROR_SUCCESS;
}
bool ReadText(const std::filesystem::path& path, std::string& text) {
	std::error_code ec;
	if (!std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) > 8u * 1024 * 1024) return false;
	std::ifstream file(path, std::ios::binary);
	if (!file.is_open()) return false;
	std::stringstream buffer;
	buffer << file.rdbuf();
	text = buffer.str();
	return true;
}
bool SavePreset(const std::string& name, std::string& error) {
	const auto folder = PresetFolder() / Utf8ToWide(name);
	std::error_code ec;
	std::filesystem::create_directories(folder, ec);
	if (ec) { error = "could not create " + WideToUtf8(folder.wstring()); return false; }
	if (!WriteText(folder / L"settings.json", BuildSnapshot()) ||
		!WriteText(folder / L"effects.json", ParticleFxRef().PresetJson()) ||
		!WriteText(folder / L"environment.json", Environment::ConfigPresetSceneJson())) {
		error = "could not write the preset files";
		return false;
	}
	return true;
}
bool LoadPreset(const std::string& name, std::string& error) {
	const auto folder = PresetFolder() / Utf8ToWide(name);
	std::string settings, effects, environment;
	JsonValue root;
	if (!ReadText(folder / L"settings.json", settings) || !JsonParse(settings, root) || root.type != JsonValue::Type::Object) {
		error = "the preset is missing or damaged";
		return false;
	}
	// Defaults first, then the preset over them: a setting the preset does not have is left where a
	// fresh install has it, not where it was. The panel's layout and the render folder are the
	// user's, not the preset's.
	const auto ui = g_ui;
	const auto folderBefore = RenderOutputSettingsRef().folder;
	if (g_defaultRootValid) ApplySettingsRoot(g_defaultRoot);
	ApplySettingsRoot(root);
	g_ui = ui;
	++g_uiRevision;
	Keybinds_MarkSettingsDirty();
	RenderOutputSettingsRef().folder = folderBefore;
	FilmmakerSettings_AcceptCurrent();
	if (ReadText(folder / L"effects.json", effects)) ParticleFxRef().ApplyPresetJson(effects);
	if (ReadText(folder / L"environment.json", environment) && !Environment::LoadConfigPresetScene(environment, error)) {
		error = "the environment did not load: " + error;
		return false;
	}
	return true;
}
} // namespace

const std::vector<std::string>& FilmmakerSettings_Presets() {
	if (!g_presetsRead) ReadPresets();
	return g_presets;
}
const std::string& FilmmakerSettings_Preset() { return g_preset; }

void FilmmakerSettings_RunCommand(int argc, advancedfx::ICommandArgs* args, const char* cmd) {
	const char* action = argc >= 3 ? args->ArgV(2) : "";
	if (0 == _stricmp(action, "preset")) {
		const std::string op = argc >= 4 ? args->ArgV(3) : "", name = argc >= 5 ? args->ArgV(4) : "";
		if (op == "list") {
			ReadPresets();
			for (const auto& p : g_presets) advancedfx::Message("%s\n", p.c_str());
			return;
		}
		if ((op != "save" && op != "load" && op != "delete") || !ValidPresetName(name)) {
			advancedfx::Warning("%s settings preset save|load|delete \"<name>\" | list\n"
				"    - a name is 1-48 letters, numbers, spaces, - or _.\n", cmd);
			return;
		}
		std::string error;
		if (op == "save") {
			if (!SavePreset(name, error)) { advancedfx::Warning("mirv_filmmaker: preset not saved: %s\n", error.c_str()); return; }
			g_preset = name;
			ReadPresets();
			advancedfx::Message("mirv_filmmaker: config preset \"%s\" saved.\n", name.c_str());
		} else if (op == "load") {
			if (!LoadPreset(name, error)) { advancedfx::Warning("mirv_filmmaker: preset \"%s\": %s\n", name.c_str(), error.c_str()); return; }
			g_preset = name;
			advancedfx::Message("mirv_filmmaker: config preset \"%s\" loaded.\n", name.c_str());
		} else {
			const auto folder = PresetFolder() / Utf8ToWide(name);
			std::error_code ec;
			for (const wchar_t* file : {L"settings.json", L"effects.json", L"environment.json"}) std::filesystem::remove(folder / file, ec);
			std::filesystem::remove(folder, ec);
			if (g_preset == name) g_preset.clear();
			ReadPresets();
			advancedfx::Message("mirv_filmmaker: config preset \"%s\" deleted.\n", name.c_str());
		}
		return;
	}
	if (0 == _stricmp(action, "ui") && argc >= 5) {
		FilmmakerSettings_SetUi(args->ArgV(3), args->ArgV(4));
		return;
	}
	if (0 == _stricmp(action, "save")) {
		g_quiet = false; g_quietSnapshot.clear(); // an explicit save is the operator overriding the hold
		FilmmakerSettings_Flush();
		advancedfx::Message("mirv_filmmaker: settings saved.\n");
		return;
	}
	if (0 == _stricmp(action, "reset")) {
		const char* group = argc >= 4 ? args->ArgV(3) : "";
		if (FilmmakerSettings_ResetGroup(group))
			advancedfx::Message("mirv_filmmaker: %s reset to defaults.\n", group);
		else
			advancedfx::Warning("mirv_filmmaker: unknown settings group \"%s\". Use one of: "
				"viewFx, smoothView, handheld, viewmodel, camFov, lighting, flags, all.\n", group);
		return;
	}
	advancedfx::Message(
		"%s settings ui <key> <value>\n"
		"%s settings save\n"
		"%s settings reset viewFx|smoothView|handheld|viewmodel|camFov|lighting|flags|all\n"
		"    - back to the values the modules were constructed with (what a fresh install has).\n"
		"%s settings preset save|load|delete \"<name>\" | list\n"
		"    - everything set in CONFIG under a name: every tab's settings, the particle effects and the environment.\n",
		cmd, cmd, cmd, cmd);
}

} // namespace Filmmaker
