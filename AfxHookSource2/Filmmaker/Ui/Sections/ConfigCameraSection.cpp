// Config › Camera: the camera effects as eight cards. Smooth View and Handheld Camera move the view;
// Weapon Recoil, Weapon Bob and Viewmodel move and place the gun; Depth of Field, Lens Flare and Lens
// Rain are the lens. The list holds the cards, each with its own on/off switch; the inspector holds
// the selected card's controls (ConfigCameraMotion.cpp and ConfigCameraLens.cpp), and the head holds
// its Reset and master switch. This replaces the CAMERA tab of the Panorama Config panel
// (ConfigHudCameraTabJs.h, ConfigHudLensTabJs.h) with the same controls and the same console lines.
//
// Rules kept from the Panorama cards: a card's master switch and Reset sit in its head, so a card can
// be switched off and reset without reading its rows; when a card's master switch is off, its child
// controls desaturate and a top NoticeBanner gives a 1-click enable affordance (GAZE-07).

#include "ConfigCameraUi.h"
#include "EffectsButtonRow.h"   // ConfirmRow

#include <vector>

namespace Filmmaker {
namespace Ui {

namespace {

enum Card { kSmooth = 0, kHandheld, kRecoil, kBob, kViewmodel, kDof, kFlare, kRain, kCardCount };

// The card's edge colour in the list (UiTheme Edge::).
constexpr ImU32 kEdgeView = Edge::View;
constexpr ImU32 kEdgeRecoil = Edge::Recoil;
constexpr ImU32 kEdgeBob = Edge::Bob;
constexpr ImU32 kEdgeViewmodel = Edge::Viewmodel;
constexpr ImU32 kEdgeFlare = Edge::Flare;
constexpr ImU32 kEdgeRain = Edge::Rain;

struct CardInfo {
	const char* name;      // English; T() at draw
	const char* group;     // the list caption it sits under
	ImU32 edge;
	const char* toggle;    // the master switch's console line, nullptr: the card has none
	const char* tip;       // the switch's tooltip
};

const CardInfo kCards[kCardCount] = {
	{ TX("Smooth view"), TX("Motion"), kEdgeView, "mirv_filmmaker smoothview toggle", TX("Adds breathing, strafe tilt, and movement effects.") },
	{ TX("Handheld camera"), TX("Motion"), kEdgeView, "mirv_filmmaker handheld toggle", TX("Adds natural handheld camera movement.") },
	{ TX("Weapon recoil"), TX("Weapon"), kEdgeRecoil, "mirv_filmmaker weaponrecoil toggle",
		TX("The weapon kicks back and the muzzle climbs with each shot, then it settles.") },
	{ TX("Weapon bob"), TX("Weapon"), kEdgeBob, "mirv_filmmaker weaponbob toggle",
		TX("The gun sways as the player moves, lags and rotates behind the aim, and breathes at rest. Moves the weapon, not the view.") },
	{ TX("Viewmodel"), TX("Weapon"), kEdgeViewmodel, nullptr, nullptr },
	{ TX("Depth of field"), TX("Lens"), kEdgeView, "mirv_filmmaker lens dof toggle quiet",
		TX("Blurs what is in front of and behind the focus distance.") },
	{ TX("Lens flare"), TX("Lens"), kEdgeFlare, "mirv_filmmaker lens flare toggle quiet",
		TX("Adds lens flare to the brightest small lights in the picture.") },
	{ TX("Lens rain"), TX("Lens"), kEdgeRain, "mirv_filmmaker lens rain toggle quiet", TX("Show water on the lens while scene weather is raining.") },
};

bool CardOn(const ConfigCameraModel& m, int card) {
	switch (card) {
	case kSmooth: return m.smoothView.on;
	case kHandheld: return m.handheld.on;
	case kRecoil: return m.recoil.on;
	case kBob: return m.bob.on;
	case kDof: return m.lens.On(LensModel::DofOn);
	case kFlare: return m.lens.On(LensModel::FlareOn);
	case kRain: return m.lens.On(LensModel::RainOn);
	default: return false;
	}
}

bool CardAtDefault(const ConfigCameraModel& m, int card) {
	switch (card) {
	case kSmooth: return m.smoothView.isDefault;
	case kHandheld: return m.handheld.isDefault;
	case kRecoil: return m.recoil.isDefault && m.recoil.pivot.isDefault && !m.recoil.pivot.marker;
	case kBob: return m.bob.isDefault && m.bob.pivot.isDefault && !m.bob.pivot.marker;
	case kViewmodel: return m.viewmodel.isDefault;
	case kDof: return m.lens.dofDefault;
	case kFlare: return m.lens.flareDefault;
	default: return m.lens.rainDefault;
	}
}

bool AllCardsAtDefault(const ConfigCameraModel& m) {
	for (int i = 0; i < kCardCount; ++i)
		if (!CardAtDefault(m, i)) return false;
	return true;
}

// A card's Reset: the same lines the Panorama header chip ran, in the same order.
void ResetCard(Actions& act, int card) {
	switch (card) {
	case kSmooth: act.Run("mirv_filmmaker smoothview reset"); act.Run("mirv_filmmaker fisheye off"); break;
	case kHandheld: act.Run("mirv_filmmaker handheld reset quiet"); break;
	case kRecoil:
		act.Run("mirv_filmmaker weaponrecoil reset quiet");
		act.Run("mirv_filmmaker pivot recoil reset");
		act.Run("mirv_filmmaker pivotorb recoil off quiet");
		break;
	case kBob:
		act.Run("mirv_filmmaker weaponbob reset");
		act.Run("mirv_filmmaker pivot bob reset");
		act.Run("mirv_filmmaker pivotorb bob off quiet");
		break;
	case kViewmodel: act.Run("mirv_viewmodel reset"); act.Run("mirv_fov default"); act.Run("mirv_filmmaker legs on"); break;
	case kDof: act.Run("mirv_filmmaker lens reset dof quiet"); break;
	case kFlare: act.Run("mirv_filmmaker lens reset flare quiet"); break;
	default: act.Run("mirv_filmmaker lens reset rain quiet"); break;
	}
}

void AppendPivotUndo(std::vector<std::string>& out, const char* owner, const WeaponPivotModel& pv) {
	static const char* const axes[3] = { "fwd", "right", "up" };
	for (int i = 0; i < WeaponPivotModel::kClasses; ++i) {
		if (!pv.known[i]) continue;
		const char* cls = WeaponPivotModel::ClassName(i);
		for (int a = 0; a < 3; ++a)
			out.push_back(Fmt("mirv_filmmaker pivot %s set %s %s %.1f", owner, cls, axes[a], (double)pv.table[i][a]));
	}
	if (pv.marker) out.push_back(Fmt("mirv_filmmaker pivotorb %s on quiet", owner));
}

// Builds a lossless command snapshot to restore a single card after ResetCard().
// Only called for full-state cards (for kRecoil, strictly when m.recoil.overrides == 0).
std::vector<std::string> CaptureUndoSnapshot(const ConfigCameraModel& m, int card) {
	std::vector<std::string> cmds;
	switch (card) {
	case kSmooth: {
		const auto& s = m.smoothView;
		cmds.push_back(Fmt("mirv_filmmaker smoothview %s", s.on ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker fisheye %s", s.fisheye ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker smoothview falling %s quiet", s.falling ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker smoothview jumping %s quiet", s.jumping ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker smoothview healthSway %s quiet", s.healthSway ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker smoothview tiltEnabled %s quiet", s.tiltEnabled ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker smoothview tiltInv %s quiet", s.tiltInvert ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker smoothview breathX %.2f quiet", (double)s.breathX));
		cmds.push_back(Fmt("mirv_filmmaker smoothview breathY %.2f quiet", (double)s.breathY));
		cmds.push_back(Fmt("mirv_filmmaker smoothview standAmp %.2f quiet", (double)s.standAmp));
		cmds.push_back(Fmt("mirv_filmmaker smoothview walkAmp %.2f quiet", (double)s.walkAmp));
		cmds.push_back(Fmt("mirv_filmmaker smoothview runAmp %.2f quiet", (double)s.runAmp));
		cmds.push_back(Fmt("mirv_filmmaker smoothview tilt %.0f quiet", (double)s.tilt));
		cmds.push_back(Fmt("mirv_filmmaker smoothview tiltSpeed %.1f quiet", (double)s.tiltSpeed));
		break;
	}
	case kHandheld: {
		const auto& h = m.handheld;
		cmds.push_back(Fmt("mirv_filmmaker handheld %s quiet", h.on ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker handheld viewmodel %s quiet", h.viewmodelDecoupled ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker handheld centerlock %s quiet", h.centerLockOn ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker handheld centerlockpct %.0f quiet", (double)h.centerLock));
		cmds.push_back(Fmt("mirv_filmmaker handheld drift %.0f quiet", (double)h.drift));
		cmds.push_back(Fmt("mirv_filmmaker handheld driftdir %.0f quiet", (double)h.driftDir));
		cmds.push_back(Fmt("mirv_filmmaker handheld tilt %.0f quiet", (double)h.tilt));
		cmds.push_back(Fmt("mirv_filmmaker handheld variance %.0f quiet", (double)h.variance));
		cmds.push_back(Fmt("mirv_filmmaker handheld curve %.0f quiet", (double)h.curve));
		cmds.push_back(Fmt("mirv_filmmaker handheld speed %.0f quiet", (double)h.speed));
		cmds.push_back(Fmt("mirv_filmmaker handheld regrip %.0f quiet", (double)h.regrip));
		cmds.push_back(Fmt("mirv_filmmaker handheld period %.0f quiet", (double)h.period));
		if (!h.idle.empty()) cmds.push_back(Fmt("mirv_filmmaker handheld preset idle %s quiet", h.idle.c_str()));
		if (!h.walk.empty()) cmds.push_back(Fmt("mirv_filmmaker handheld preset walk %s quiet", h.walk.c_str()));
		if (!h.run.empty()) cmds.push_back(Fmt("mirv_filmmaker handheld preset run %s quiet", h.run.c_str()));
		break;
	}
	case kRecoil: {
		const auto& r = m.recoil;
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil %s quiet", r.on ? "on" : "off"));
		if (!r.style.empty()) cmds.push_back(Fmt("mirv_filmmaker weaponrecoil style %s quiet", r.style.c_str()));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil amount %.0f quiet", (double)r.amount));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil punch %.0f quiet", (double)r.punch));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil rotation %.0f quiet", (double)r.rotation));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil snap %.0f quiet", (double)r.snap));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil recovery %.0f quiet", (double)r.recovery));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil camerarot %.0f quiet", (double)r.camRot));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil camerapos %.0f quiet", (double)r.camPos));
		cmds.push_back(Fmt("mirv_filmmaker weaponrecoil cameraroll %.0f quiet", (double)r.camRoll));
		AppendPivotUndo(cmds, "recoil", r.pivot);
		break;
	}
	case kBob: {
		const auto& b = m.bob;
		cmds.push_back(Fmt("mirv_filmmaker weaponbob %s quiet", b.on ? "on" : "off"));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob amount %.0f quiet", (double)b.amount));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob sway %.0f quiet", (double)b.sway));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob tilt %.0f quiet", (double)b.tilt));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob rate %.0f quiet", (double)b.rate));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob stepsync %.0f quiet", (double)b.stepSync));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob looksway %.0f quiet", (double)b.lookSway));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob inertia %.0f quiet", (double)b.inertia));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob idle %.0f quiet", (double)b.idle));
		cmds.push_back(Fmt("mirv_filmmaker weaponbob camera %.0f quiet", (double)b.cameraShare));
		AppendPivotUndo(cmds, "bob", b.pivot);
		break;
	}
	case kViewmodel: {
		const auto& v = m.viewmodel;
		cmds.push_back(v.camFovOn ? std::string(Fmt("mirv_fov %.0f", (double)v.camFov)) : std::string("mirv_fov default"));
		cmds.push_back(Fmt("mirv_filmmaker legs %s", v.fpLegs ? "on" : "off"));
		cmds.push_back(Fmt("mirv_viewmodel enabled %d", v.perPlayer ? 0 : 1));
		if (!v.perPlayer) {
			const bool anyOwn = v.ownX || v.ownY || v.ownZ || v.ownFov || v.ownLeftHanded;
			const bool standinModified = !anyOwn && (v.x != 0.0f || v.y != 0.0f || v.z != 0.0f || v.fov != 68.0f || v.leftHanded);
			if (anyOwn || standinModified) {
				const std::string sx = (v.ownX || standinModified) ? std::string(Fmt("%.2f", (double)v.x)) : std::string("*");
				const std::string sy = (v.ownY || standinModified) ? std::string(Fmt("%.2f", (double)v.y)) : std::string("*");
				const std::string sz = (v.ownZ || standinModified) ? std::string(Fmt("%.2f", (double)v.z)) : std::string("*");
				const std::string sf = (v.ownFov || standinModified) ? std::string(Fmt("%.0f", (double)v.fov)) : std::string("*");
				const std::string sl = (v.ownLeftHanded || standinModified) ? std::string(v.leftHanded ? "1" : "0") : std::string("*");
				cmds.push_back(Fmt("mirv_viewmodel set %s %s %s %s %s", sx.c_str(), sy.c_str(), sz.c_str(), sf.c_str(), sl.c_str()));
			}
		}
		break;
	}
	case kDof:
	case kFlare:
	case kRain: {
		const LensModel& L = m.lens;
		const char* prefix = card == kDof ? "dof." : card == kFlare ? "flare." : "rain.";
		const size_t plen = std::strlen(prefix);
		for (int i = 0; i < LensModel::Count; ++i) {
			const char* key = LensModel::KeyName(i);
			if (std::strncmp(key, prefix, plen) != 0) continue;
			cmds.push_back(Fmt("mirv_filmmaker lens set %s %.6g quiet", key, (double)L[i]));
		}
		if (card == kDof && !L.irisMask.empty() && (int)std::lround(L[LensModel::DofShape]) == 5)
			cmds.push_back(Fmt("mirv_filmmaker lens iris mask %s quiet", L.irisMask.c_str()));
		if (card == kRain && L.rainPreview)
			cmds.push_back("mirv_filmmaker lens rain preview toggle quiet");
		break;
	}
	default: break;
	}
	return cmds;
}

// ASCII lower-casing, for the shape word inside a sentence (the Panorama summary lower-cased it too).
std::string Lower(const char* s) {
	std::string out = s;
	for (char& ch : out)
		if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
	return out;
}

int Rounded(float v) { return (int)std::lround(v); }

// What the card is doing, in the values you would otherwise open it to read.
std::string CardSummary(const ConfigCameraModel& m, int card) {
	switch (card) {
	case kSmooth: {
		const auto& s = m.smoothView;
		if (!s.on) return s.fisheye ? std::string(T("Off")) + " \xC2\xB7 " + T("Fisheye Lens") : std::string(T("Off"));
		return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Breathing"), s.tiltEnabled ? TF("tilt {0}", Rounded(s.tilt)) : T("tilt off"),
			(s.falling || s.jumping || s.fisheye) ? T("effects on") : T("effects off"));
	}
	case kHandheld: {
		const auto& h = m.handheld;
		if (!h.on) return T("Off");
		if (h.centerLockOn)
			return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", TF("Drift {0}%", Rounded(h.drift)), TF("curves {0}%", Rounded(h.curve)),
				TF("lock {0}%", Rounded(h.centerLock)));
		return Fmt("%s \xC2\xB7 %s", TF("Drift {0}%", Rounded(h.drift)), TF("curves {0}%", Rounded(h.curve)));
	}
	case kRecoil: {
		const auto& r = m.recoil;
		if (!r.on) return T("Off");
		return Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", TF("{0}% kick", Rounded(r.amount)),
			r.style == "style2" ? T("snappy") : r.style == "style1" ? T("springy") : T("grounded"), TF("camera {0}%", Rounded(r.camRot)));
	}
	case kBob: {
		const auto& b = m.bob;
		if (!b.on) return T("Off");
		return Fmt("%s %d%% \xC2\xB7 %s \xC2\xB7 %s", T("Amount"), Rounded(b.amount), TF("sway {0}%", Rounded(b.sway)),
			TF("camera share {0}%", Rounded(b.cameraShare)));
	}
	case kViewmodel: {
		const auto& v = m.viewmodel;
		std::string s = Fmt("%s %d\xC2\xB0 \xC2\xB7 ", T("FOV"), Rounded(v.camFovOn ? v.camFov : 90.0f));
		if (v.perPlayer) {
			s += T("Per-player");
		} else {
			const std::string wfov = std::string(TF("weapon FOV {0}", Rounded(v.fov))) + CfgCam::kDegree;
			s += Fmt("%s \xC2\xB7 %s \xC2\xB7 %s", T("Shared"), wfov.c_str(),
				v.leftHanded ? T("left-handed") : T("right-handed"));
		}
		return s;
	}
	case kDof: {
		const LensModel& L = m.lens;
		if (!L.On(LensModel::DofOn)) return T("Off");
		const bool zone = L.On(LensModel::DofMode);
		const bool follow = L.On(LensModel::DofFollowFov);
		const float focal = (follow && L.focalNow > 0.0f) ? L.focalNow : L[LensModel::DofFocalLength];
		std::string s;
		const int dbg = std::clamp(Rounded(L[LensModel::DofDebug]), 0, 3);
		if (dbg == 1) s = std::string(T("Blur map")) + " \xC2\xB7 ";
		else if (dbg == 2) s = std::string(T("Focus")) + " \xC2\xB7 ";
		else if (dbg == 3) s = std::string(T("Zebra")) + " \xC2\xB7 ";
		if (zone) {
			s += T("Zones");
		} else {
			if (L.On(LensModel::DofAuto)) s += std::string(T("Auto")) + " \xC2\xB7 ";
			s += Fmt("%.0fmm f/%.1f", (double)focal, (double)L[LensModel::DofFstop]);
		}
		static const char* const shapes[] = { TX("Circle"), TX("Polygon"), TX("Star"), TX("Heart"), TX("Ring"), TX("Custom") };
		const int shape = std::clamp(Rounded(L[LensModel::DofShape]), 0, 5);
		s += " \xC2\xB7 " + Lower(T(shapes[shape]));
		if (L[LensModel::DofGamma] > 0.0f) s += std::string(" \xC2\xB7 ") + TF("gamma {0}", Fmt("%.1f", (double)L[LensModel::DofGamma]));
		return s;
	}
	case kFlare: {
		const LensModel& L = m.lens;
		if (!L.On(LensModel::FlareOn)) return T("Off");
		const int ghosts = Rounded(L[LensModel::FlareGhosts]);
		std::string s = L.On(LensModel::FlareDebug) ? std::string(T("Flare only")) + " \xC2\xB7 " : std::string();
		s += Fmt("%s \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %s", TN(ghosts, "{0} ghost", "{0} ghosts"),
			L[LensModel::FlareStreak] > 0.0f ? T("streak on") : T("streak off"),
			L[LensModel::FlareStar] > 0.0f ? T("spikes on") : T("spikes off"),
			TF("from {0}", Fmt("%.2f", (double)L[LensModel::FlareThreshold])));
		return s;
	}
	default: {
		const LensModel& L = m.lens;
		if (!L.On(LensModel::RainOn)) return T("Off");
		std::string s = L.rainPreview ? std::string(T("Rain only")) + " \xC2\xB7 " : std::string();
		s += Fmt("%s %.0f%% \xC2\xB7 %s", T("Amount"), (double)L[LensModel::RainAmount],
			TF("slide {0}", Fmt("%.1f", (double)L[LensModel::RainSlide])));
		return s;
	}
	}
}

class ConfigCameraSection final : public Section {
public:
	Workspace Space() const override { return Workspace::Config; }
	const char* Key() const override { return "config.camera"; }
	const char* Label() const override { return TX("Camera"); }
	Icon RailIcon() const override { return Icon::Camera; }

	// ------------------------------------------------------------------------------------- list
	bool HasList(PanelCtx&) override { return true; }

	float List(PanelCtx& c, const Rect& area, float scroll) override {
		const ConfigCameraModel& m = c.m.configCamera;
		const float rowH = S(Metric::ListRowH);
		float y = area.min.y - scroll;
		const int sel = Selected(c);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		const char* lastGroup = nullptr;
		for (int i = 0; i < kCardCount; ++i) {
			const CardInfo& info = kCards[i];
			if (!lastGroup || strcmp(lastGroup, info.group) != 0) {
				if (lastGroup) y += S(Metric::SpaceSm);
				lastGroup = info.group;
				const float capH = S(26.0f);
				const float ty = y + (capH - TextSize(FontRole::Tiny, "A").y) * 0.5f + S(2.0f);
				Caption(dl, ImVec2(area.min.x + S(14.0f), ty), Ink::Faint, T(info.group), 1.6f, FontRole::Tiny);
				y += capH;
			}
			const std::string meta = CardSummary(m, i);
			const bool wasOn = CardOn(m, i);
			bool on = wasOn;
			bool toggled = false;
			ListRowSpec spec;
			spec.name = T(info.name);
			spec.meta = meta.c_str();
			spec.selected = i == sel;
			spec.marker = ListRowSpec::Marker::Square;
			spec.markerColor = (!info.toggle || wasOn) ? info.edge : Fade(info.edge, 0.28f);
			spec.hasSwitch = info.toggle != nullptr;
			spec.switchOn = &on;
			spec.switchChanged = &toggled;
			const float h = std::max(rowH, ListRowHeight(spec, area.W()));
			ImGui::PushID(i);
			const bool clicked = ListRow("card", Rect(area.min.x, y, area.max.x, y + h), spec);
			ImGui::PopID();
			if (clicked && i != sel) {
				c.Value("config.camera.card", 0.0f) = (float)i;
				c.ui.Touch();
				DisarmConfirms();
			}
			if (toggled && info.toggle) {
				c.act.Run("%s", info.toggle);
				// Turning an OFF card ON opens its inspector in 1 click; turning OFF keeps current selection for A/B muting.
				if (!wasOn && i != sel) {
					c.Value("config.camera.card", 0.0f) = (float)i;
					c.ui.Touch();
					DisarmConfirms();
				}
			}
			y += h;
		}
		y += S(8.0f);
		return y - (area.min.y - scroll);
	}

	// ------------------------------------------------------------------------------------- head
	void Head(PanelCtx& c, InspectorHead& h) override {
		const int card = Selected(c);
		const CardInfo& info = kCards[card];
		m_caption = std::string(T("Camera")) + " \xC2\xB7 " + T(info.group);
		const std::string note = CardSummary(c.m.configCamera, card);
		m_summary = (info.toggle && CardOn(c.m.configCamera, card)) ? std::string(T("On")) + " \xC2\xB7 " + note : note;
		h.caption = m_caption.c_str();
		h.title = T(info.name);
		h.titleNote = nullptr;
		h.summary = m_summary.c_str();
	}

	float HeadActionsWidth(PanelCtx& c) override {
		const int card = Selected(c);
		const float gap = S(8.0f);
		float w = ButtonWidth(T("Reset"));
		if (kCards[card].toggle) w += gap + S(Metric::SwitchW) + S(6.0f);
		if (card == kRecoil) w += gap + ButtonWidth(T("Test Shot"));
		return w;
	}

	void HeadActions(PanelCtx& c, const Rect& r) override {
		const int card = Selected(c);
		const CardInfo& info = kCards[card];
		const float gap = S(8.0f), h = S(Surf().controlH);
		const float y = r.Center().y - h * 0.5f;
		float x = r.max.x;
		if (info.toggle) {
			bool on = CardOn(c.m.configCamera, card);
			const float w = S(Metric::SwitchW) + S(6.0f);
			if (Switch("master", Rect(x - w, r.min.y, x, r.max.y), on)) c.act.Run("%s", info.toggle);
			Tooltip(T(info.tip));
			x -= w + gap;
		}
		const float rw = ButtonWidth(T("Reset"));
		if (Button("reset", Rect(x - rw, y, x, y + h), T("Reset"), ButtonKind::Quiet, !CardAtDefault(c.m.configCamera, card))) {
			if (card == kRecoil && c.m.configCamera.recoil.overrides > 0) {
				// Hidden slot/type overrides are not mirrored in ConfigCameraModel: guard with inline confirm instead of a lossy Undo.
				m_recoilResetArmed = true;
				ClearUndo();
			} else {
				m_undoCard = card;
				m_undoCmds = CaptureUndoSnapshot(c.m.configCamera, card);
				m_undoStart = ImGui::GetTime();
				m_undoUntil = m_undoStart + 8.0;
				if (card == kDof) m_lens.lastLook[0] = -1;
				else if (card == kFlare) m_lens.lastLook[1] = -1;
				else if (card == kRain) m_lens.lastLook[2] = -1;
				ResetCard(c.act, card);
			}
		}
		x -= rw + gap;
		if (card == kRecoil) {
			const float tw = ButtonWidth(T("Test Shot"));
			// Keep strictly <= 1 solid Gold Primary CTA: when Recoil is OFF, the top NoticeBanner [On] is Primary.
			const ButtonKind testKind = c.m.configCamera.recoil.on ? ButtonKind::Primary : ButtonKind::Plain;
			if (Button("test", Rect(x - tw, y, x, y + h), T("Test Shot"), testKind, true, nullptr))
				c.act.Run("mirv_filmmaker weaponrecoil test");
			Tooltip(TF("Fires one kick with the settings you are editing. Shortcut: press {0} while Config is open.", c.m.shell.keyRecoilTest.c_str()));
		}
	}

	// ------------------------------------------------------------------------------------- inspector
	const char* CardWords(int card) override {
		switch (card) {
		case kSmooth: return "Smooth view;Fisheye Lens;Strafe Tilt;Breathing";
		case kHandheld: return "Handheld camera";
		case kRecoil: return "Weapon recoil";
		case kBob: return "Weapon bob";
		case kViewmodel: return "Viewmodel;Field of view;Weapon FOV;First-person legs;Left-handed";
		case kDof: return "Depth of field";
		case kFlare: return "Lens flare";
		case kRain: return "Lens rain";
		default: return nullptr;
		}
	}

	int Tabs(PanelCtx& c, const InspectorTab*& out) override {
		static const InspectorTab handheld[] = {
			{ TX("Movement"), "config.camera.hh.general config.camera.hh.movement" },
			{ TX("Curves"), "config.camera.hh.curves" },
		};
		static const InspectorTab recoil[] = {
			{ TX("Weapon"), "config.camera.wr.weapon" },
			{ TX("Camera Shake"), "config.camera.wr.shake" },
			{ TX("Pivot"), "config.camera.wr.pivot" },
		};
		static const InspectorTab bob[] = {
			{ TX("Walk"), "config.camera.wb.walk" },
			{ TX("Look"), "config.camera.wb.look" },
			{ TX("Pivot"), "config.camera.wb.pivot" },
		};
		static const InspectorTab dof[] = {
			{ TX("Focus"), "config.camera.dof.focus", "Focus distance;Aperture;Focal length" },
			{ TX("Bokeh"), "config.camera.dof.bokeh" },
		};
		static const InspectorTab flare[] = {
			{ TX("Look"), "config.camera.flare.look" },
			{ TX("Detail"), "config.camera.flare.detail", "Lens dirt" },
		};
		switch (Selected(c)) {
		case kHandheld: out = handheld; return 2;
		case kRecoil: out = recoil; return 3;
		case kBob: out = bob; return 3;
		case kDof: out = dof; return 2;
		case kFlare: out = flare; return 2;
		default: out = nullptr; return 0;
		}
	}

	void Inspector(PanelCtx& c, Column& col) override {
		const int card = Selected(c);
		const CardInfo& info = kCards[card];

		// Inline lossless Undo bar after single-card Reset (8s wall-clock hold; clears once edited again).
		if (m_undoCard == card && !m_undoCmds.empty()) {
			const double now = ImGui::GetTime();
			if (now > m_undoUntil || (now > m_undoStart + 0.35 && !CardAtDefault(c.m.configCamera, card))) {
				ClearUndo();
			} else if (NoticeBanner("resetundo", col, NoticeTone::Ok, T(info.name), T("Reset to defaults"), T("Undo"), ButtonKind::Toggled)) {
				for (const std::string& cmd : m_undoCmds) c.act.Run("%s", cmd.c_str());
				ClearUndo();
			}
		}

		// Tier-2 inline confirmation when Reset on Recoil would wipe hidden per-slot/type overrides.
		if (card == kRecoil && m_recoilResetArmed) {
			const int ov = c.m.configCamera.recoil.overrides;
			if (ov <= 0) {
				m_recoilResetArmed = false;
			} else {
				const int answer = ConfirmRow(col, "recoilreset",
					TN(ov, "All weapons. {0} override set.", "All weapons. {0} overrides set."), T("Reset"));
				if (answer == 1) ResetCard(c.act, kRecoil);
				if (answer != 0) m_recoilResetArmed = false;
			}
		}

		// Calm inline enable banner when viewing an OFF toggleable card (eliminates GAZE-07 confusion).
		if (info.toggle && !CardOn(c.m.configCamera, card)) {
			if (NoticeBanner("offcard", col, NoticeTone::Info, T(info.name), T(info.tip), T("On"), ButtonKind::Primary))
				c.act.Run("%s", info.toggle);
		}

		switch (card) {
		case kSmooth: CfgCam::SmoothViewCard(c, col); break;
		case kHandheld: CfgCam::HandheldCard(c, col); break;
		case kRecoil: CfgCam::RecoilCard(c, col, m_recoil); break;
		case kBob: CfgCam::BobCard(c, col); break;
		case kViewmodel: CfgCam::ViewmodelCard(c, col); break;
		case kDof: CfgCam::DofCard(c, col, m_lens); break;
		case kFlare: CfgCam::FlareCard(c, col, m_lens); break;
		default: CfgCam::RainCard(c, col, m_lens); break;
		}

		// Section-global footer separated by >=2x whitespace + subtle hairline from card-specific rows.
		col.Gap(Metric::GroupGap);
		{
			const Rect sep = col.Take(1.0f);
			ImGui::GetWindowDrawList()->AddLine(ImVec2(sep.min.x, sep.min.y), ImVec2(sep.max.x, sep.min.y), Surf().line, 1.0f);
		}
		col.Gap(Metric::SpaceMd);

		bool keep = c.m.configCamera.keepCamera;
		if (!c.m.shell.Live()) { // a private match loads no demo
			if (SwitchRow("keep", col, T("Keep between demos"), keep, nullptr))
				c.act.Run("mirv_filmmaker effects keep camera %s", keep ? "on" : "off");
			Tooltip(TF("Carries {0} into the next demo you load. Off, each new demo starts from the defaults.",
				T("Smooth View, Handheld, Weapon Bob, recoil, lens effects, Field of view and Viewmodel")));
		}
		const bool canResetAll = !AllCardsAtDefault(c.m.configCamera);
		if (!canResetAll) m_globalResetArmed = false;
		if (Ui::ConfirmedButton(col, "resetcam", m_globalResetArmed, T("Reset camera"),
			T("Reset every camera setting?"), T("Reset camera"), T("Cancel"), canResetAll)) {
			ClearUndo();
			m_recoilResetArmed = false;
			m_lens = CfgCam::LensUi{};
			c.act.Run("mirv_filmmaker effects reset camera");
		}
	}

	bool Escape(PanelCtx&) override {
		if (m_recoilResetArmed || m_globalResetArmed || !m_recoil.deleteArmed.empty()) {
			DisarmConfirms();
			return true;
		}
		return false;
	}

	void Leave(PanelCtx&) override {
		DisarmConfirms();
		ClearUndo();
		m_recoil.scopeMismatchSeen = false;
	}

	// ------------------------------------------------------------------------------------- status
	void Status(PanelCtx& c, StatusLine& s) override {
		const DemoModel& d = c.m.demo;
		switch (d.view) {
		case DemoModel::View::ThirdPerson: s.mode = T("Third person"); break;
		case DemoModel::View::FreeCam: s.mode = T("Free cam"); break;
		case DemoModel::View::Path: s.mode = T("Path camera"); break;
		case DemoModel::View::Follow: s.mode = T("Follow"); break;
		default: s.mode = T("First person"); break;
		}
		s.badge = nullptr;
		m_who = d.spectated;
		s.headline = m_who.c_str();
		s.headlineNote = nullptr;
		// Which cards are on, so the picture can be read against them.
		m_on.clear();
		for (int i = 0; i < kCardCount; ++i) {
			if (!kCards[i].toggle || !CardOn(c.m.configCamera, i)) continue;
			if (!m_on.empty()) m_on += " \xC2\xB7 ";
			m_on += TF("{0} on", T(kCards[i].name));
		}
		s.detail = m_on.empty() ? nullptr : m_on.c_str();
	}

	int Shortcuts(PanelCtx& c, const Shortcut*& out) override {
		static Shortcut keys[] = {
			{ { "T" }, 1, TX("Test Shot") },
		};
		keys[0].keys[0] = c.m.shell.keyRecoilTest.c_str();
		out = keys;
		return (int)(sizeof(keys) / sizeof(keys[0]));
	}

private:
	// The selected card: UI-only state, kept with the shell's values so a layout switch keeps it.
	static int Selected(PanelCtx& c) {
		return std::clamp((int)c.Value("config.camera.card", 0.0f), 0, kCardCount - 1);
	}

	void DisarmConfirms() {
		m_recoilResetArmed = false;
		m_globalResetArmed = false;
		m_recoil.deleteArmed.clear();
	}

	void ClearUndo() {
		m_undoCard = -1;
		m_undoCmds.clear();
		m_undoStart = 0.0;
		m_undoUntil = 0.0;
	}

	// Strictly non-persisted transient UI state (never stored in ShellState c.Value()/c.Flag()).
	CfgCam::RecoilUi m_recoil;
	CfgCam::LensUi m_lens;
	bool m_recoilResetArmed = false;
	bool m_globalResetArmed = false;
	int m_undoCard = -1;
	double m_undoStart = 0.0;
	double m_undoUntil = 0.0;
	std::vector<std::string> m_undoCmds;
	std::string m_caption, m_summary, m_who, m_on;
};

} // namespace

Section* MakeConfigCameraSection() {
	static ConfigCameraSection s;
	return &s;
}

} // namespace Ui
} // namespace Filmmaker
