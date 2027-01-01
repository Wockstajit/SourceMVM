// Fills Ui::ConfigCameraModel from the camera and lens features: Smooth View, Handheld, Weapon Recoil,
// Weapon Bob (with the two pivot hinges), the viewmodel and the shot's field of view, and the lens
// (depth of field, flare, rain).
//
// The shake and lens modules already publish their whole state as JSON for the Panorama tab
// (AppendStateJson), and that JSON is the one description of what each knob reads (rounding, the
// "at defaults" flags, which scope a recoil edit lands in). This reads the same text rather than
// reaching into the modules a second time, so the native section and the tab cannot disagree.
// Smooth View, the viewmodel and the shot's FOV have plain getters and are read directly.

#include "UiModelFill.h"

#include "../../Config/EffectsPersistence.h"
#include "../../Cosmetics/CosmeticModelSwap.h"
#include "../../Filmmaker.h"
#include "../../Lens/LensFx.h"
#include "../../Movie/FirstPersonLegs.h"
#include "../../Movie/HandheldCam.h"
#include "../../Movie/RecoilPivotMarker.h"
#include "../../Movie/SmoothView.h"
#include "../../Movie/WeaponBob.h"
#include "../../Movie/WeaponPivot.h"
#include "../../Movie/WeaponRecoil.h"
#include "../../Platform/JsonParser.h"
#include "../../../MirvCommands.h"
#include "../../../ViewModel.h"

#include <sstream>
#include <string>

namespace Filmmaker {
namespace Ui {

namespace {

// Typed reads of one JSON object; a missing key leaves the fallback.
struct Reader {
	const JsonValue* o = nullptr;

	const JsonValue* Get(const char* key) const { return o ? o->Find(key) : nullptr; }
	bool Bool(const char* key, bool def = false) const { const JsonValue* v = Get(key); return v ? v->AsBool(def) : def; }
	float Num(const char* key, float def = 0.0f) const { const JsonValue* v = Get(key); return v ? (float)v->AsNumber(def) : def; }
	std::string Str(const char* key) const { const JsonValue* v = Get(key); return v ? v->AsString() : std::string(); }
};

// Parses what one module appended. Every AppendStateJson writes members with a leading comma, so the
// pieces are wrapped into one object.
bool ParseMembers(const std::string& text, JsonValue& out) {
	if (text.size() < 2 || text[0] != ',') return false;
	return JsonParse("{" + text.substr(1) + "}", out);
}

void ReadPivot(const Reader& r, const char* prefix, WeaponPivotModel& out) {
	const std::string k = prefix;
	out.liveClass = r.Str((k + "Class").c_str());
	out.weapon = r.Str((k + "Weapon").c_str());
	out.isDefault = r.Bool((k + "Default").c_str(), true);
	const JsonValue* table = r.Get((k + "Table").c_str());
	for (int i = 0; i < WeaponPivotModel::kClasses; ++i) {
		const JsonValue* e = table ? table->Find(WeaponPivotModel::ClassName(i)) : nullptr;
		const JsonValue* p = e ? e->Find("p") : nullptr;
		out.known[i] = p && p->arr.size() >= 3;
		for (int a = 0; a < 3; ++a) out.table[i][a] = out.known[i] ? (float)p->arr[a].AsNumber() : 0.0f;
	}
}

} // namespace

void FillConfigCameraModel(ConfigCameraModel& out) {
	static const ConfigCameraModel* s_lastOut = nullptr;
	const bool resetOut = (s_lastOut != &out);
	s_lastOut = &out;

	// Smooth View: plain getters.
	{
		SmoothView& sv = SmoothViewRef();
		ConfigCameraModel::SmoothView& m = out.smoothView;
		m.on = sv.Enabled();
		m.fisheye = Fisheye_Enabled();
		m.falling = sv.FallingEnabled();
		m.jumping = sv.JumpingEnabled();
		m.healthSway = sv.HealthSwayEnabled();
		m.tiltEnabled = sv.TiltEnabled();
		m.tiltInvert = sv.TiltInvert();
		m.breathX = (float)sv.BreathFreqX();
		m.breathY = (float)sv.BreathFreqY();
		m.standAmp = (float)sv.StandBreathAmp();
		m.walkAmp = (float)sv.WalkBreathAmp();
		m.runAmp = (float)sv.RunBreathAmp();
		m.tilt = (float)sv.TiltFactor();
		m.tiltSpeed = (float)sv.TiltSmoothSpeed();
		m.isDefault = sv.SettingsAreDefault() && !m.fisheye;
	}

	// Handheld (parsed only when its state JSON changes).
	{
		static std::string s_hhText;
		static ConfigCameraModel::Handheld s_hhParsed;
		std::ostringstream members;
		HandheldCamRef().AppendStateJson(members);
		std::string text = members.str();
		if (text != s_hhText) {
			s_hhText.swap(text);
			s_hhParsed = ConfigCameraModel::Handheld();
			JsonValue root;
			if (ParseMembers(s_hhText, root)) {
				const Reader r{ &root };
				ConfigCameraModel::Handheld& m = s_hhParsed;
				m.on = r.Bool("handheldOn");
				m.viewmodelDecoupled = r.Bool("hhVmDecoupled");
				m.centerLockOn = r.Bool("hhCenterLockOn");
				m.centerLock = r.Num("hhCenterLock", 100.0f);
				m.drift = r.Num("hhDrift");
				m.driftDir = r.Num("hhDriftDir");
				m.tilt = r.Num("hhTilt");
				m.variance = r.Num("hhVariance");
				m.curve = r.Num("hhCurve");
				m.speed = r.Num("hhSpeed", 100.0f);
				m.regrip = r.Num("hhRegrip");
				m.period = r.Num("hhPeriod", 10.0f);
				m.idle = r.Str("hhIdle");
				m.walk = r.Str("hhWalk");
				m.run = r.Str("hhRun");
			}
			out.handheld = s_hhParsed;
		} else if (resetOut) {
			out.handheld = s_hhParsed;
		}
		out.handheld.isDefault = HandheldCamRef().SettingsAreDefault();
	}

	// Weapon Recoil, with its pivot hinge and the marker orb (parsed only when changed).
	{
		static std::string s_wrText;
		static ConfigCameraModel::Recoil s_wrParsed;
		std::ostringstream members;
		WeaponRecoilRef().AppendStateJson(members);
		WeaponPivotRecoilRef().AppendStateJson(members, "pvr");
		std::string text = members.str();
		if (text != s_wrText) {
			s_wrText.swap(text);
			s_wrParsed = ConfigCameraModel::Recoil();
			JsonValue root;
			if (ParseMembers(s_wrText, root)) {
				const Reader r{ &root };
				ConfigCameraModel::Recoil& m = s_wrParsed;
				m.on = r.Bool("wrOn");
				m.amount = r.Num("wrAmount");
				m.punch = r.Num("wrPunch");
				m.rotation = r.Num("wrRot");
				m.snap = r.Num("wrSnap", 100.0f);
				m.recovery = r.Num("wrRecovery", 100.0f);
				m.camRot = r.Num("wrCamRot");
				m.camPos = r.Num("wrCamPos");
				m.camRoll = r.Num("wrCamRoll");
				m.style = r.Str("wrStyle");
				m.scope = r.Str("wrScope");
				m.scopeKey = r.Str("wrScopeKey");
				m.scopeOwn = r.Bool("wrScopeOwn");
				m.scopeCovers = r.Bool("wrScopeCovers", true);
				if (const JsonValue* ov = r.Get("wrOverrides")) m.overrides = (int)ov->arr.size();
				m.live = r.Str("wrLive");
				m.liveType = r.Str("wrLiveType");
				m.liveSlot = r.Str("wrLiveSlot");
				if (const JsonValue* presets = r.Get("wrPresets")) {
					for (const JsonValue& p : presets->arr) {
						const Reader pr{ &p };
						ConfigCameraModel::Recoil::Preset e;
						e.name = pr.Str("name");
						e.scope = pr.Str("scope");
						e.key = pr.Str("key");
						m.presets.push_back(std::move(e));
					}
				}
				ReadPivot(r, "pvr", m.pivot);
			}
			out.recoil = s_wrParsed;
		} else if (resetOut) {
			out.recoil = s_wrParsed;
		}
		out.recoil.isDefault = WeaponRecoilRef().SettingsAreDefault();
		out.recoil.pivot.marker = RecoilPivotMarkerRef().Enabled(WeaponPivotOwner::Recoil);
		out.recoil.pivot.markerShowing = RecoilPivotMarkerRef().Showing(WeaponPivotOwner::Recoil);
	}

	// Weapon Bob, with its pivot hinge and the marker orb (parsed only when changed).
	{
		static std::string s_wbText;
		static ConfigCameraModel::Bob s_wbParsed;
		std::ostringstream members;
		WeaponBobRef().AppendStateJson(members);
		WeaponPivotBobRef().AppendStateJson(members, "pvb");
		std::string text = members.str();
		if (text != s_wbText) {
			s_wbText.swap(text);
			s_wbParsed = ConfigCameraModel::Bob();
			JsonValue root;
			if (ParseMembers(s_wbText, root)) {
				const Reader r{ &root };
				ConfigCameraModel::Bob& m = s_wbParsed;
				m.on = r.Bool("wbOn");
				m.amount = r.Num("wbAmount");
				m.sway = r.Num("wbSway");
				m.tilt = r.Num("wbTilt");
				m.rate = r.Num("wbRate", 100.0f);
				m.stepSync = r.Num("wbStep");
				m.lookSway = r.Num("wbLook");
				m.inertia = r.Num("wbInertia");
				m.idle = r.Num("wbIdle");
				m.cameraShare = r.Num("wbCam");
				ReadPivot(r, "pvb", m.pivot);
			}
			out.bob = s_wbParsed;
		} else if (resetOut) {
			out.bob = s_wbParsed;
		}
		out.bob.isDefault = WeaponBobRef().SettingsAreDefault();
		out.bob.pivot.marker = RecoilPivotMarkerRef().Enabled(WeaponPivotOwner::Bob);
		out.bob.pivot.markerShowing = RecoilPivotMarkerRef().Showing(WeaponPivotOwner::Bob);
	}

	// Viewmodel and the shot's own field of view.
	{
		const ViewmodelState vm = Viewmodel_State();
		ConfigCameraModel::Viewmodel& m = out.viewmodel;
		m.perPlayer = !vm.universal;
		m.leftHanded = vm.leftHanded;
		m.ogViewmodel = BowieOgViewmodel_Enabled();
		m.fov = vm.fov;
		m.x = vm.offsetX;
		m.y = vm.offsetY;
		m.z = vm.offsetZ;
		m.ownX = vm.ownX;
		m.ownY = vm.ownY;
		m.ownZ = vm.ownZ;
		m.ownFov = vm.ownFov;
		m.ownLeftHanded = vm.ownLeftHanded;
		m.camFovOn = MirvFov_Enabled();
		const float fov = MirvFov_Value();
		m.camFov = (float)(int)(fov + (fov >= 0.f ? 0.5f : -0.5f));   // whole degrees, as the slider shows
		m.fpLegs = FirstPersonLegs_Shown();
		m.isDefault = Viewmodel_IsDefault() && !m.camFovOn && m.fpLegs;
	}

	// Lens: parsed only when its state JSON changes.
	{
		static std::string s_lensText;
		static LensModel s_lensParsed;
		std::ostringstream members;
		LensFx_AppendStateJson(members);
		std::string text = members.str();
		if (text != s_lensText) {
			s_lensText.swap(text);
			s_lensParsed = LensModel();
			JsonValue root;
			if (ParseMembers(s_lensText, root)) {
				const JsonValue* lens = root.Find("lens");
				const Reader r{ lens };
				LensModel& m = s_lensParsed;
				for (int i = 0; i < LensModel::Count; ++i) m.v[i] = r.Num(LensModel::KeyName(i));
				m.dofDefault = r.Bool("dofDefault", true);
				m.flareDefault = r.Bool("flareDefault", true);
				m.rainDefault = r.Bool("rainDefault", true);
				m.rainPreview = r.Bool("rainPreview");
				m.irisMask = r.Str("irisMask");
				m.hfov = r.Num("hfov");
				m.focalNow = r.Num("focalNow");
			}
			out.lens = s_lensParsed;
		} else if (resetOut) {
			out.lens = s_lensParsed;
		}
	}

	out.keepCamera = EffectsPersistence_Keep("camera");
}

} // namespace Ui
} // namespace Filmmaker
